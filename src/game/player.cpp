#include "game/player.h"

#include <optional>

namespace et {
namespace {
constexpr float kClimbTime = 0.25f;
constexpr float kLetGoTime = 0.5f;  // Orig: Cyprien.Sco, timer "PCyp.Climb.Jump"
// The wall for climbing in front of his chest, hands or knees.
MeshHit climbable(const CollisionWorld& w, Vec3 feet, Vec3 into, int* mover = nullptr) {
    constexpr float kProbe = 0.1f;
    for (const float z : {0.6f, 1.0f, 0.25f})
        if (const MeshHit h = w.castMesh(feet + Vec3{0, 0, z}, into, Player::kRadius + 0.25f, kProbe, mover); h.hit && h.surface & kClimbs && std::fabs(h.normal.z) < 0.7f) return h;
    return {};
}
constexpr Vec3 kHalf{Player::kRadius, Player::kRadius, Player::kHeight / 2};
constexpr Vec3 kToCentre{0, 0, Player::kHeight / 2};

// Height at which the player's feet rest around `feet`, treating them as flat so
// that stair edges carry the full weight. Looks from `up` above to `down` below.
std::optional<float> supportHeight(const CollisionWorld& w, Vec3 feet, Vec3 ahead, float up, float down) {
    std::optional<float> best;
    const auto probe = [&](Vec3 offset) {
        const Vec3 from = feet + offset + Vec3{0, 0, up + 0.01f};
        const MeshHit h = w.castMesh(from, {0, 0, -1}, up + down + 0.02f, 0);
        if (!h.hit || h.normal.z < TriangleMesh::kFloor) return;
        // On a slope the round underside rests above the centre of the plane.
        const float plane = from.z - h.distance + (h.normal.x * offset.x + h.normal.y * offset.y) / h.normal.z;
        const float z = plane + Player::kRadius * (1 / h.normal.z - 1);
        if (z <= feet.z + up + 0.01f && (!best || z > *best)) best = z;
    };
    constexpr float ring = Player::kRadius * 0.9f, diagonal = ring * 0.7071f;
    probe({});
    probe(ahead * ring);
    for (const auto& [x, y] : {std::pair{ring, 0.f}, {-ring, 0.f}, {0.f, ring}, {0.f, -ring}, {diagonal, diagonal},
                               {-diagonal, diagonal}, {diagonal, -diagonal}, {-diagonal, -diagonal}})
        probe({x, y, 0});
    return best;
}
// A strip on a wall, like the trim of a door: a wall is there and nothing under the middle of him.
// Returns the way off it, or nothing.
Vec3 offNarrowLedge(const CollisionWorld& w, Vec3 feet) {
    if (w.castMesh(feet + Vec3{0, 0, 0.3f}, {0, 0, -1}, 0.6f, 0).hit) return {};
    Vec3 off{};
    constexpr float d = 0.7071f;
    for (const Vec3 to : {Vec3{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {d, d, 0}, {-d, d, 0}, {d, -d, 0}, {-d, -d, 0}})
        for (const float z : {0.35f, 0.8f})
            if (const MeshHit h = w.castMesh(feet + Vec3{0, 0, z}, to, Player::kRadius + 0.08f, 0); h.hit && std::fabs(h.normal.z) < 0.5f) off -= to;
    return length(off) > 0 ? normalize(off) : Vec3{};
}
}  // namespace

void Player::teleport(Vec3 p) {
    *this = Player{};
    position = previous = p;
}

void Player::placed(Vec3 p, float dt) {
    const Vec3 before = position, step = p - before;
    teleport(p);
    state = State::Ground;
    if (dt > 0 && length(step) < 0.1f) {  // no jump: he walks
        previous = before;
        velocity = Vec3{step.x, step.y, 0} * (1 / dt);
    }
}

void Player::letGo() {
    if (!held()) return;
    state = State::Air;
    halt();
    climbing_ = {};
    regrab_ = kLetGoTime;
    buffer_ = coyote_ = 0;
}

void Player::launch(float speed) {
    state = State::Air;
    velocity.z = speed;
    buffer_ = coyote_ = takeOff_ = 0;
    cuts_ = 2;
    platform_ = -1;
    ++jumps_;
}

void Player::push(Vec3 v) {
    inertia_ += Vec3{v.x, v.y, 0};
    velocity += v;
    takeOff_ = 0;
    if (v.z > 0) {
        state = State::Air;
        buffer_ = coyote_ = 0;
        cuts_ = 2;
        platform_ = -1;
    }
}

void Player::halt() {
    velocity = inertia_ = {};
    speed_ = takeOff_ = 0;
}

void Player::step(const PlayerInput& in, const PhysicsSettings& s, const CollisionWorld& w, float dt) {
    previous = position;
    previousStepOffset_ = stepOffset_;
    stepOffset_ *= std::exp(-18.0f * dt);
    buffer_ = in.jumpPressed ? s.jumpBuffer : std::max(0.0f, buffer_ - dt);
    regrab_ = std::max(0.0f, regrab_ - dt);

    // A seesaw or a lift takes what hangs from it along.
    if ((state == State::Hanging || state == State::Climbing) && platform_ >= 0 && platform_ < int(w.movers.size())) {
        const Mat4 now = w.movers[std::size_t(platform_)].motion(), carried = affineInverse(platformMotion_) * now;
        for (Vec3* p : {&position, &stand_, &climbFrom_, &climbTo_}) *p = transformPoint(*p, carried);
        platformMotion_ = now;
    }
    if (state == State::Climbing) {
        climb_ += dt / kClimbTime;
        position = lerp(climbFrom_, climbTo_, std::min(climb_, 1.0f));
        if (climb_ >= 1.0f) state = State::Air;  // lands on the next step
        return;
    }
    if (state == State::Hanging) {
        const bool away = dot(in.move, wall_) < -0.5f;
        hung_ += dt;
        if (fromWall_ && away && !in.dropPressed && s.climb) {  // back down the wall
            state = State::OnWall;
            position.z -= 0.05f;
        } else if (in.dropPressed || away) {
            state = State::Air;
            regrab_ = s.ledgeRegrabDelay;
        } else if (in.jumpPressed || (hung_ > 0.2f && dot(in.move, wall_) > 0.5f)) {
            climbFrom_ = position;
            climbTo_ = stand_;
            climb_ = 0;
            buffer_ = 0;
            state = State::Climbing;
        }
        return;
    }
    if (platform_ >= 0 && platform_ < int(w.movers.size())) {  // carried along
        const Mat4 now = w.movers[std::size_t(platform_)].motion();
        position = transformPoint(position, affineInverse(platformMotion_) * now);
    }
    platform_ = -1;
    if (state == State::OnWall) climbWall(in, s, w, dt);
    else move(in, s, w, dt);
}

// Turns towards the stick, fast when it is the other way round: then he is there at once. This goes
// by leaps, so it keeps to the 60 a second of the original. Orig: EvilTwin.exe 0x00432710, 0x004A9B10
void Player::turn(Vec3 towards, const PhysicsSettings& s, float dt) {
    constexpr float kFrame = 1 / 60.0f;
    turnClock_ = std::min(turnClock_ + dt, 4 * kFrame);
    const Vec3 want = normalize(Vec3{towards.x, towards.y, 0});
    for (; turnClock_ >= kFrame * 0.999f; turnClock_ -= kFrame) {
        const Vec3 now = directionFrom(facing, 0);
        const float rate = s.turnSlow + (s.turnFast - s.turnSlow) * (1 - dot(now, want)) * 0.5f;
        Vec3 next = now + (want - now) * std::min(rate * kFrame, 1.0f);
        if (length(next) < 0.01f) next = want;
        facing = std::atan2(-next.x, next.y);
    }
}

// Orig: Cyprien.Sco, "PCYP SoGImp ! -> Jmp" and "PCYP Grd Pct -> VI So": a little extra
// forward, most when he walks; SuperCyprien loses some.
void Player::setOff(const PhysicsSettings& s) {
    const bool super = s.minRunSpeed > 0;
    float extra;
    if (super) extra = speed_ < 5.5f ? -1.05f * speed_ / 5.5f : -1.05f * std::max(0.0f, 1 - (speed_ - 5.5f) / 1.1f);
    else extra = speed_ < 0.3f ? 2.5f * speed_ : speed_ < 1 ? 0.75f - 0.375f * (speed_ - 0.3f) / 0.7f : 0.375f;
    inertia_ += directionFrom(facing, 0) * extra;
    velocity.z = s.jumpSpeed;
    state = State::Air;
    takeOff_ = buffer_ = coyote_ = 0;
    cuts_ = 0;
    platform_ = -1;
    ++jumps_;
}

// Orig: EvilTwin.exe 0x00423060 (speed) and 0x00423A60 (falling), rules of Cyprien.Sco
void Player::move(const PlayerInput& in, const PhysicsSettings& s, const CollisionWorld& w, float dt) {
    const bool grounded = state == State::Ground;
    coyote_ = grounded ? s.coyoteTime : std::max(0.0f, coyote_ - dt);
    if (coyote_ <= 0) takeOff_ = 0;

    const float stick = std::min(length(in.move), 1.0f);
    const bool steering = in.steers && stick > 0.01f;
    if (steering && !in.strafes) turn(in.move, s, dt);
    else turnClock_ = 0;
    const float way = !in.strafes ? facing : steering ? std::atan2(-in.move.x, in.move.y) : heading_;
    if (in.steers || grounded) {
        float want = steering ? s.minRunSpeed + (s.runSpeed - s.minRunSpeed) * stick : 0;
        if (!grounded) {
            speed_ = want;
            heading_ = way;
        } else {
            // Turned round: first slides to a stop.
            if (speed_ > 0 && std::cos(way - heading_) < 0.1f) {
                want = 0;
            } else {
                heading_ = way;
            }
            const float missing = want - speed_;
            braking_ = missing < -s.decelSnap;
            if (missing > s.accelSnap) speed_ = want - missing * std::exp(-s.accel * dt);
            else if (missing < -s.decelSnap) speed_ = want - missing * std::exp(-s.decel * dt);
            else speed_ = want;
        }
    }
    if (grounded) inertia_ = {};
    inertia_ += Vec3{in.force.x, in.force.y, 0} * dt;
    if (length(inertia_) > 40) inertia_ = normalize(inertia_) * 40;
    if (s.edgeStop && grounded && w.mesh && takeOff_ <= 0 && speed_ > 0 && (!steering || stick < 0.6f || braking_)) {
        // Not over an edge by accident: only when he is sent there.
        const Vec3 ahead = directionFrom(heading_, 0);
        if (!supportHeight(w, position + ahead * (speed_ * dt + kRadius * 0.5f), ahead, s.stepHeight, 1)) speed_ = 0;
    }
    const Vec3 flat = directionFrom(heading_, 0) * speed_ + inertia_;
    velocity.x = flat.x;
    velocity.y = flat.y;

    jumpAge_ += dt;
    if (takeOff_ > 0) {
        if ((takeOff_ -= dt) <= 0) setOff(s);
    } else if ((buffer_ > 0 || in.jumpPressed) && coyote_ > 0) {
        buffer_ = jumpAge_ = 0;
        takeOff_ = speed_ < 0.3f ? s.takeOffStanding : s.takeOffRunning;
        if (takeOff_ <= 0) setOff(s);
    }
    constexpr float kRises = 0.7f;  // "- CypSoGUp -"
    const float until[2] = {s.jumpCutTime1, s.jumpCutTime2};
    while (cuts_ < 2 && state == State::Air && !in.jumpHeld && jumpAge_ >= until[cuts_] && jumpAge_ < kRises) {
        velocity.z -= s.jumpCut;
        ++cuts_;
    }
    float gravity = state == State::Ground || coyote_ > 0 ? s.groundGravity : s.gravity;
    if (in.hover) {
        gravity = velocity.z = 0;
        cuts_ = 2;
    }
    if (in.force.z != 0) {
        gravity -= in.force.z;
        if (grounded && gravity < 0) state = State::Air;
        cuts_ = 2;
    }

    // Trapezoidal integration: jump height is independent of the step size.
    const float dz = velocity.z * dt - 0.5f * gravity * dt * dt;
    // Steam and fans lift him no faster than he can fall ("PCyp.VitZ.Max"; that the original limits the
    // way up too is not traced). Without it the steam of the fly swamp threw him far above the level.
    velocity.z = std::clamp(velocity.z - gravity * dt, -s.maxFallSpeed, in.force.z > 0 ? s.maxFallSpeed : 60.0f);

    if (w.mesh) moveMesh(w, in, s, dz, dt);
    else moveBoxes(w, in, s, dz, dt);
}

void Player::moveMesh(const CollisionWorld& w, const PlayerInput& in, const PhysicsSettings& s, float dz, float dt) {
    constexpr Capsule body{kRadius, kHeight};
    const bool wasGrounded = state == State::Ground;
    Vec3 delta{(velocity.x + in.carried.x) * dt, (velocity.y + in.carried.y) * dt, std::max(dz, -s.maxFallSpeed * dt)};
    if (slip_ > 0) {  // off a narrow strip: nothing takes him back onto it
        slip_ -= dt;
        const float into = std::min(dot(delta, off_), 0.0f);
        delta += off_ * (1.5f * dt - into);
    }
    const Vec3 flat{delta.x, delta.y, 0};

    // Steps of less than half the radius, so thin floors are never skipped.
    const int steps = 1 + int(length(delta) / (kRadius * 0.4f));
    Vec3 p = position;
    CapsuleContacts hit;
    for (int i = 0; i < steps; ++i) {
        p += delta * (1.0f / float(steps));
        const CapsuleContacts c = w.resolve(p, body);
        if (c.ground) { hit.ground = true; hit.groundNormal = c.groundNormal; }
        if (c.wall) { hit.wall = true; hit.wallNormal = c.wallNormal; hit.climb |= c.climb; }
        hit.ceiling |= c.ceiling;
    }

    if (wasGrounded && dz <= 0) {
        const Vec3 ahead = length(flat) > 0 ? normalize(flat) : Vec3{};
        // Step over a low edge that blocks the way.
        if (hit.wall && dot(flat, hit.wallNormal) < 0) {
            Vec3 q = position + flat + ahead * 0.04f;
            if (const auto z = supportHeight(w, q, ahead, s.stepHeight, 0); z && *z > p.z + 0.01f) {
                q.z = *z;
                if (!w.overlaps(q + Vec3{0, 0, 0.01f}, body)) { p = q; hit.wall = false; hit.ground = true; }
            }
        }
        // Follow stairs and slopes down instead of becoming airborne.
        if (const auto z = supportHeight(w, p, ahead, 0.05f, s.stepHeight)) {
            Vec3 q{p.x, p.y, *z};
            if (q.z < p.z ? !hit.ground : !w.overlaps(q + Vec3{0, 0, 0.01f}, body)) p = q;
            hit.ground = true;
        }
        const float jump = p.z - position.z;
        if (std::fabs(jump) > 0.06f) stepOffset_ -= jump;  // smoothed on screen only
    }
    // Landing on a strip too narrow to hold him: he slides off and falls on.
    if (!wasGrounded && hit.ground && dz <= 0)
        if (const Vec3 off = offNarrowLedge(w, p); length(off) > 0) {
            off_ = off;
            slip_ = 0.25f;
            velocity.z = std::max(velocity.z, -2.0f);
            hit.ground = false;
        }
    // Wedged between a wall and a rock, or in the fork of a tree: none of it is a floor, yet he
    // does not come down. Without this he stays there "falling", faster and faster, unable to jump.
    const bool heldUp = dz <= 0 && !hit.ground && p.z - position.z > 0.25f * dz;
    held_ = heldUp && velocity.z < -1 ? held_ + dt : 0;
    wedged_ = heldUp && (wedged_ || held_ > 0.1f);
    if (wedged_) {
        hit.ground = true;
        hit.groundNormal = {0, 0, 1};
        slip_ = 0;
        velocity.z = 0;
    }
    position = p;

    if (hit.wall) {
        const float into = velocity.x * hit.wallNormal.x + velocity.y * hit.wallNormal.y;
        if (into < 0) { velocity.x -= hit.wallNormal.x * into; velocity.y -= hit.wallNormal.y * into; }
    }
    if (hit.ground && dz <= 0) {
        // Orig: Objects/Cyprien.Sco, "PCyp.VitZ.Max" and "PCyp.Cht.Max.Bcl && Sol && Hit"
        if (!wasGrounded && velocity.z <= -s.maxFallSpeed)
            hardLanding_ = !(w.castMesh(position + Vec3{0, 0, 0.1f}, {0, 0, -1}, 0.4f, 0).surface & kSoft);
        state = State::Ground;
        velocity.z = 0;
        if (!w.movers.empty()) {
            w.castMesh(position + Vec3{0, 0, 0.1f}, {0, 0, -1}, 0.3f, 0, &platform_);
            if (platform_ >= 0) platformMotion_ = w.movers[std::size_t(platform_)].motion();
        }
    } else {
        state = State::Air;
        if (hit.ceiling && velocity.z > 0) velocity.z = 0;
    }
    if (state == State::Air) grabMesh(in, s, w);
    if (!hit.climb) contact_ = 0;
    if (hit.climb && s.climb && !held()) grabWall(in, s, w, -hit.wallNormal, dt);
}

// Takes hold by himself: of what is in front of his chest, his hands or his head, also when he
// just misses it.
void Player::grabMesh(const PlayerInput& in, const PhysicsSettings& s, const CollisionWorld& w) {
    if (!s.ledgeGrab || regrab_ > 0) return;
    constexpr float kProbe = 0.1f;
    const Vec3 dir = length(in.move) > 0.2f ? normalize(in.move) : directionFrom(facing, 0);
    for (const float z : {kHeight * 0.7f, kHeight * 0.95f, kHeight * 0.4f, kHeight + s.ledgeReach * 0.6f}) {
        const MeshHit h = w.castMesh(position + Vec3{0, 0, z}, dir, kRadius + s.ledgeGap, kProbe);
        if (!h.hit || std::fabs(h.normal.z) > 0.5f) continue;
        const Vec3 into = -normalize(Vec3{h.normal.x, h.normal.y, 0});
        if (!wantsGrab(in, s, into)) continue;
        const float gap = std::max(0.0f, (h.distance + kProbe) * dot(dir, into) - kRadius);
        Vec3 at, stand;
        int mover = -1;
        if (findLedge(w, into, gap, s.ledgeReach, at, stand, &mover) && !clears(at.z + kHeight, s)) return hang(at, stand, into, &w, mover);
    }
}

bool Player::findLedge(const CollisionWorld& w, Vec3 into, float gap, float reach, Vec3& at, Vec3& stand, int* mover) const {
    constexpr Capsule body{kRadius, kHeight};
    // Look down on the wall from above: is there a floor near the hands? First at its very edge.
    const Vec3 close = position + into * std::max(gap - 0.01f, 0.0f);
    for (const float in : {kRadius + 0.05f, 2 * kRadius + 0.05f}) {
        const Vec3 probe = close + into * in + Vec3{0, 0, kHeight + reach};
        int under = -1;
        const MeshHit top = w.castMesh(probe, {0, 0, -1}, 2 * reach, 0, &under);
        if (!top.hit || top.normal.z < TriangleMesh::kFloor) continue;
        const float z = probe.z - top.distance;
        at = {close.x, close.y, z - kHeight};
        const Vec3 inside = close + into * (2 * kRadius + 0.05f);
        stand = {inside.x, inside.y, z + 0.03f};
        if (!w.overlaps(stand, body) && !w.overlaps(at, body)) {
            if (mover) *mover = under;
            return true;
        }
    }
    return false;
}

bool Player::clears(float edge, const PhysicsSettings& s) const {
    return velocity.z > 0 && position.z + velocity.z * velocity.z / (2 * s.gravity) > edge + 0.05f;
}

// In the air at once, from the ground when he keeps walking at it.
// Orig: Cyprien.Sco, "PCyp.So && Mov.Climb" and "PCyp.Clb.Frt && Ani.Grd"
void Player::grabWall(const PlayerInput& in, const PhysicsSettings&, const CollisionWorld& w, Vec3 into, float dt) {
    if (regrab_ > 0) return;
    if (state == State::Ground) {
        if (dot(in.move, into) < 0.7f) { contact_ = 0; return; }
        if ((contact_ += dt) < 0.12f) return;
    } else if (dot(directionFrom(facing, 0), into) < 0.5f) {
        return;
    }
    const MeshHit h = climbable(w, position, into, &platform_);
    if (!h.hit) { platform_ = -1; return; }
    if (platform_ >= 0) platformMotion_ = w.movers[std::size_t(platform_)].motion();
    state = State::OnWall;
    wall_ = -normalize(Vec3{h.normal.x, h.normal.y, 0});
    facing = std::atan2(-wall_.x, wall_.y);
    velocity = climbing_ = {};
    halt();
    contact_ = buffer_ = coyote_ = 0;
}

void Player::climbWall(const PlayerInput& in, const PhysicsSettings& s, const CollisionWorld& w, float dt) {
    constexpr Capsule body{kRadius, kHeight};
    const Vec3 along{wall_.y, -wall_.x, 0};  // to his right
    // With the camera behind him the stick is that of the original: forward is up.
    const bool seen = dot(in.ahead, wall_) > 0.35f;
    float up = dot(in.move, seen ? in.ahead : wall_), side = dot(in.move, seen ? Vec3{in.ahead.y, -in.ahead.x, 0} : along);
    if (std::fabs(up) < 0.2f) up = 0;
    if (std::fabs(side) < 0.2f) side = 0;
    climbing_ = {side, 0, up};
    if (in.dropPressed || !s.climb) return letGo();
    if (in.jumpPressed) {
        // Orig: Cyprien.Sco, "PCyp.Climb.Jmp": 1 m/s off the wall, 2 to the side, 0..5 up; all times 1.5.
        const bool chosen = length(in.move) > 0.2f;
        letGo();
        push(along * (3 * side) - wall_ * 1.5f + Vec3{0, 0, chosen ? 3.75f * (1 + up) : 0.0f});
        ++jumps_;
        return;
    }
    Vec3 at, stand;
    if (int mover = -1; up > 0 && findLedge(w, wall_, 0, 0.08f, at, stand, &mover)) {
        hang(at, stand, wall_, &w, mover);
        fromWall_ = true;
        return;
    }
    const auto settle = [&](Vec3 p) {  // stays at the same distance of the wall
        const CapsuleContacts c = w.resolve(p, body);
        int mover = -1;
        const MeshHit h = climbable(w, p, wall_, &mover);
        if (!h.hit) return false;
        if (c.ground && up < 0) {
            state = State::Ground;
            regrab_ = kLetGoTime;
            climbing_ = {};
        }
        p += wall_ * (h.distance + 0.1f - kRadius - 0.01f);
        w.resolve(p, body);
        position = p;
        wall_ = -normalize(Vec3{h.normal.x, h.normal.y, 0});
        facing = std::atan2(-wall_.x, wall_.y);
        platform_ = mover;
        if (mover >= 0) platformMotion_ = w.movers[std::size_t(mover)].motion();
        return true;
    };
    const Vec3 rise{0, 0, up * s.climbSpeed * dt}, step = along * (side * s.climbSideSpeed * dt);
    if (settle(position + rise + step) || settle(position + rise) || settle(position + step)) return;
    climbing_ = {};
    if (!settle(position)) letGo();  // it went away
}

void Player::moveBoxes(const CollisionWorld& w, const PlayerInput& in, const PhysicsSettings& s, float dz, float dt) {
    Vec3 c = position + kToCentre;
    const int hitX = w.slide(c, kHalf, 0, velocity.x * dt);
    const int hitY = w.slide(c, kHalf, 1, velocity.y * dt);
    const int hitZ = w.slide(c, kHalf, 2, std::max(dz, -s.maxFallSpeed * dt));
    position = c - kToCentre;

    const Vec3 intoX{velocity.x > 0 ? 1.0f : -1.0f, 0, 0}, intoY{0, velocity.y > 0 ? 1.0f : -1.0f, 0};
    if (hitX >= 0) velocity.x = 0;
    if (hitY >= 0) velocity.y = 0;
    if (hitZ >= 0) {
        if (dz <= 0) { state = State::Ground; }
        velocity.z = 0;
    } else {
        state = State::Air;
    }
    if (state == State::Air && hitX >= 0) tryGrab(in, s, w, hitX, intoX);
    else if (state == State::Air && hitY >= 0) tryGrab(in, s, w, hitY, intoY);
    else contact_ = 0;
}

void Player::tryGrab(const PlayerInput& in, const PhysicsSettings& s, const CollisionWorld& w,
                     int box, Vec3 into) {
    if (!wantsGrab(in, s, into)) return;
    const float top = w.boxes[box].max.z;
    if (std::fabs(top - (position.z + kHeight)) > s.ledgeReach || clears(top, s)) return;
    const Vec3 at{position.x, position.y, top - kHeight};
    const Vec3 stand = at + Vec3{0, 0, kHeight + 0.01f} + into * (2 * kRadius + 0.05f);
    if (w.overlaps(stand + kToCentre, kHalf) || w.overlaps(at + kToCentre, kHalf)) return;
    hang(at, stand, into);
}

bool Player::wantsGrab(const PlayerInput& in, const PhysicsSettings& s, Vec3 into) const {
    if (!s.ledgeGrab || regrab_ > 0) return false;
    // The stick roughly at the wall, or let go while he looks at it.
    if (length(in.move) > 0.2f) return dot(normalize(in.move), into) >= 0.35f;
    return dot(directionFrom(facing, 0), into) >= 0.6f;
}

void Player::hang(Vec3 at, Vec3 stand, Vec3 into, const CollisionWorld* w, int mover) {
    platform_ = w && mover >= 0 && mover < int(w->movers.size()) ? mover : -1;
    if (platform_ >= 0) platformMotion_ = w->movers[std::size_t(platform_)].motion();
    position = at;
    stand_ = stand;
    velocity = {};
    wall_ = into;
    climbing_ = {};
    fromWall_ = false;
    hung_ = 0;
    contact_ = 0;
    halt();
    state = State::Hanging;
}
}  // namespace et
