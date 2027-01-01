#include "game/level.h"
#include "game/invisible_walls.h"

#include <set>
#include <algorithm>
#include <stdexcept>

namespace et {
namespace {
Vec3 origin(const original::SceneNode& n) { return {n.world.m[3][0], n.world.m[3][1], n.world.m[3][2]}; }
// Orig: 0x004AE880, 0x00424850: whoever is put down at a mark faces against its direction, as a
// camera looks (the marks are cameras). Nothing for a direction that is straight up or down.
std::optional<float> facing(Vec3 direction) {
    if (std::hypot(direction.x, direction.y) < 1e-3f) return std::nullopt;
    return std::atan2(direction.x, -direction.y);
}
}  // namespace

Model loadModel(const Vfs& vfs, std::string_view path, std::string_view sceneName, original::LogicData* logic,
                original::SoundBank* sounds) {
    const auto data = vfs.read(path);
    if (!data) throw std::runtime_error("file not found: " + std::string(path));
    const original::Chunk root = original::parseChunks(*data);
    if (logic) *logic = original::parseLogic(root);
    if (sounds) *sounds = original::parseSounds(root);
    std::vector<original::Scene> scenes = original::parseScenes(root);
    // The sky is a separate scene in the same space, drawn before the level.
    // Orig: EvilTwin.exe 0x00404D60 (find), 0x00405730 (draw)
    std::optional<original::Scene> sky;
    if (sceneName.empty())
        for (original::Scene& s : scenes)
            if (s.name == "Ciel") { sky = std::move(s); s.name.clear(); s.meshes.clear(); }
    std::unique_ptr<original::Scene> screen;
    for (original::Scene& s : scenes)
        if (sceneName.empty() && s.name == "GUI" && !s.emitters.empty()) {
            screen = std::make_unique<original::Scene>(std::move(s));
            s.name.clear();
            s.meshes.clear();
        }
    for (original::Scene& s : scenes)
        if (sceneName.empty() ? !s.meshes.empty() : s.name == sceneName)
            return {std::move(s), original::parseAnimations(root), std::move(sky), std::move(screen)};
    throw std::runtime_error("no usable scene in " + std::string(path));
}

Level Level::load(const Vfs& vfs, std::string_view path, const original::Scenario* scenario, const Persistent* saved,
                  const HeroModel& hero, bool openEdges) {
    original::LogicData logicData;
    Level l;
    Model model = loadModel(vfs, path, "", &logicData, &l.sounds);
    l.scene = std::move(model.scene);
    l.sky = std::move(model.sky);
    l.screen = std::move(model.screen);
    original::Scene& scene = l.scene;
    // Shadows are placed while playing; their stored position means nothing.
    l.shadows = Shadows(logicData, scene);
    for (const Shadows::Shadow& s : l.shadows.all()) scene.nodes[std::size_t(s.node)].visible = false;
    for (original::SceneNode& n : scene.nodes)
        if (n.name.starts_with("B.ombre")) n.visible = false;
    l.logic = Logic(std::move(logicData), model.animations, scene, hero);
    if (l.screen) l.logic.showScreen(*l.screen);
    std::set<std::uint32_t> used;  // clips that a rule or a film plays
    for (const original::LogicObject& o : l.logic.data().objects)
        for (const auto& r : o.references) used.insert(r.id);
    for (const auto& [key, part] : l.logic.data().parts)
        for (const auto& r : part.references) used.insert(r.id);
    for (const original::Film& f : l.logic.data().films)
        for (const original::Film::Tool& tool : f.tools)
            if (const auto it = l.logic.data().ids.find(tool.target.uid); it != l.logic.data().ids.end()) used.insert(it->second);
    // What the logic does not move repeats an idle animation.
    for (original::AnimationSet& set : model.animations) {
        bool character = false;
        for (std::size_t i = 0; i < scene.nodes.size() && !character; ++i)
            character = scene.nodes[i].id && std::find(set.targets.begin(), set.targets.end(), scene.nodes[i].id) != set.targets.end() &&
                        l.logic.isCharacter(scene, int(i));
        if (character) continue;
        original::AnimationBinding binding(set, scene);
        if (binding.empty()) continue;
        int idle = set.idle();
        // A single clip that repeats and that nothing else plays runs from the start: the animals
        // that the mirror ball casts around the room, flags, fans.
        if (idle < 0 && set.clips.size() == 1 && set.clips[0].loop && set.clips[0].animation >= 0 && !used.count(set.clips[0].id)) idle = 0;
        if (idle >= 0) {
            set.clips[std::size_t(idle)].loop = true;
            l.actors_.push_back({std::move(set), std::move(binding), idle});
        }
    }
    l.logic.start(scene, scenario, saved);
    for (const original::SceneBonus& b : scene.bonuses) {
        const bool shown = l.logic.visible[std::size_t(b.node)];
        l.pickups.push_back({b, l.place(b.node), !shown, 0, !shown});
    }

    const auto mesh = [](std::vector<Vec3> vertices, const std::vector<std::array<std::uint32_t, 3>>& triangles,
                          const Surfaces& surfaces) {
        for (Vec3& v : vertices) v = v * kMetresPerUnit;
        return std::make_shared<const TriangleMesh>(std::move(vertices), triangles, surfaces);
    };
    using Triangles = std::vector<std::array<std::uint32_t, 3>>;
    struct Soup { std::vector<Vec3> vertices; Triangles triangles; Surfaces surfaces; } solid, seen;
    // Adds triangles in scene space to the fixed part of a world, or as a mover.
    const auto add = [&](CollisionWorld Level::* world, Soup& fixed, int node, std::vector<Vec3> vertices, const Triangles& t, std::uint8_t surface = 0) {
        if (t.empty()) return;
        if (l.logic.drives(scene, node)) {
            for (Vec3& v : vertices) v = v * kMetresPerUnit;
            auto& movers = (l.*world).movers;
            const Mat4 rest = scene.nodes[std::size_t(node)].world;
            movers.push_back({std::make_shared<const TriangleMesh>(vertices, t, Surfaces(t.size(), surface)), {}, true, node});
            l.parts_.push_back({world, int(movers.size()) - 1, std::move(vertices), t, rest, rest, surface});
            return;
        }
        const auto base = std::uint32_t(fixed.vertices.size());
        fixed.vertices.insert(fixed.vertices.end(), vertices.begin(), vertices.end());
        for (const auto& k : t) fixed.triangles.push_back({base + k[0], base + k[1], base + k[2]});
        fixed.surfaces.resize(fixed.triangles.size(), surface);
    };
    // Whether the block around these reaches into the place that takes him to another level.
    const auto exits = l.logic.exits(scene);
    const auto coversExit = [&](const std::vector<Vec3>& v) {
        Vec3 lo{1e9f, 1e9f, 1e9f}, hi = -lo;
        for (const Vec3 p : v)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
        constexpr int kSteps = 6;
        for (const auto& e : exits) {
            const original::SceneZone& z = scene.zones[std::size_t(e.zone)];
            const Mat4 into = z.node >= 0 ? affineInverse(scene.nodes[std::size_t(z.node)].world) : Mat4::identity();
            for (int i = 0; i < kSteps * kSteps * kSteps; ++i) {
                const Vec3 at{lerp(lo.x, hi.x, (float(i % kSteps) + 0.5f) / kSteps), lerp(lo.y, hi.y, (float(i / kSteps % kSteps) + 0.5f) / kSteps),
                              lerp(lo.z, hi.z, (float(i / (kSteps * kSteps)) + 0.5f) / kSteps)};
                if (z.contains(transformPoint(at, into))) return true;
            }
        }
        return false;
    };
    // Whether anything can be seen where one would stand on such a block (metres).
    const auto shows = [&](const std::vector<Vec3>& vertices) {
        Vec3 lo = vertices.front(), hi = vertices.front();
        for (const Vec3& v : vertices) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
        }
        lo = lo * kMetresPerUnit;
        hi = hi * kMetresPerUnit;
        for (const auto& mesh : scene.meshes) {
            if (mesh.node < 0) continue;
            const Mat4& world = scene.nodes[std::size_t(mesh.node)].world;
            for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
                Vec3 p[3];
                for (std::size_t n = 0; n < 3; ++n) p[n] = transformPoint(mesh.vertices[mesh.indices[t + n]].position, world) * kMetresPerUnit;
                const Vec3 a = p[1] - p[0], b = p[2] - p[0];
                const float area = a.x * b.y - a.y * b.x;
                if (std::fabs(area) < 1e-6f) continue;
                for (int i = 1; i < 6; ++i)
                    for (int j = 1; j < 6; ++j) {
                        const float x = lo.x + (hi.x - lo.x) * float(i) / 6, y = lo.y + (hi.y - lo.y) * float(j) / 6;
                        const float u = ((x - p[0].x) * b.y - (y - p[0].y) * b.x) / area;
                        const float v = ((y - p[0].y) * a.x - (x - p[0].x) * a.y) / area;
                        if (u < 0 || v < 0 || u + v > 1) continue;
                        const float z = p[0].z + u * a.z + v * b.z;
                        if (z > hi.z - 1.2f && z < hi.z + 0.6f) return true;
                    }
            }
        }
        return false;
    };
    for (const original::SceneCollider& c : scene.colliders) {
        const int owner = c.owner >= 0 ? c.owner : c.node;
        if ((!c.solid && !l.logic.drives(scene, owner)) || (l.logic.isCharacter(scene, owner) && !l.logic.isBoss(scene, owner))) continue;
        std::vector<Vec3> vertices;
        const Mat4 m = scene.nodes[std::size_t(c.node)].object();
        for (const Vec3 v : c.vertices) vertices.push_back(transformPoint(v, m));
        // Solid, such a block would keep him out of the way down from the drained pool of the giant root.
        if (c.volume && coversExit(vertices)) continue;
        // Nor is an unseen one something to stand on: one floats where the steam of the fly swamp sets
        // him down, and he walked on the air there.
        if (c.box && !shows(vertices)) continue;
        add(&Level::collision, solid, owner, std::move(vertices), c.triangles, std::uint8_t((c.climb ? kClimbs : 0) | (c.soft ? kSoft : 0)));
    }
    for (const original::SceneMesh& m : scene.meshes) {
        const original::SceneNode& n = scene.nodes[std::size_t(m.node)];
        if (!m.bones.empty() || n.billboard || l.logic.isCharacter(scene, m.node) || (!n.visible && !l.logic.drives(scene, m.node))) continue;
        std::vector<Vec3> vertices, normals;
        scene.pose(m, vertices, normals);
        Triangles t;
        for (const original::SceneBatch& b : m.batches) {
            if (b.material >= 0 && scene.materials[std::size_t(b.material)].type & original::SceneMaterial::kBlended) continue;
            for (std::uint32_t i = b.first; i + 2 < b.first + b.count; i += 3)
                t.push_back({m.indices[i], m.indices[i + 1], m.indices[i + 2]});
        }
        add(&Level::cameraCollision, seen, m.node, std::move(vertices), t);
    }
    if (openEdges && l.logic.bosses.empty() && !solid.triangles.empty()) {
        Soup drawn = seen;  // and what one can look through
        for (Vec3& v : drawn.vertices) v = v * kMetresPerUnit;
        for (const original::SceneMesh& m : scene.meshes) {
            if (!m.bones.empty() || l.logic.isCharacter(scene, m.node) || (!scene.nodes[std::size_t(m.node)].visible && !l.logic.drives(scene, m.node))) continue;
            std::vector<Vec3> vertices, normals;
            scene.pose(m, vertices, normals);
            const auto base = std::uint32_t(drawn.vertices.size());
            for (const Vec3 v : vertices) drawn.vertices.push_back(v * kMetresPerUnit);
            for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) drawn.triangles.push_back({base + m.indices[i], base + m.indices[i + 1], base + m.indices[i + 2]});
        }
        if (!drawn.triangles.empty()) {
            std::vector<Vec3> metres;
            for (const Vec3 v : solid.vertices) metres.push_back(v * kMetresPerUnit);
            const std::vector<bool> needless = needlessWalls(metres, solid.triangles, solid.surfaces, TriangleMesh(drawn.vertices, drawn.triangles));
            Soup kept;
            for (std::size_t i = 0; i < needless.size(); ++i)
                if (!needless[i]) kept.triangles.push_back(solid.triangles[i]), kept.surfaces.push_back(solid.surfaces[i]);
            solid.triangles = std::move(kept.triangles);
            solid.surfaces = std::move(kept.surfaces);
        }
    }
    l.collision.mesh = mesh(std::move(solid.vertices), solid.triangles, solid.surfaces);
    l.cameraCollision.mesh = mesh(std::move(seen.vertices), seen.triangles, {});
    const bool cinema = isStory(path);  // nobody walks there
    if (l.collision.mesh->size() == 0 && l.collision.movers.empty() && !cinema) throw std::runtime_error("nothing to stand on");
    l.placeMovers(true);
    Vec3 lo = l.collision.mesh->min(), hi = l.collision.mesh->max();
    if (l.collision.mesh->size() == 0) { lo = {1e9f, 1e9f, 1e9f}; hi = -lo; }
    for (const CollisionWorld::Mover& m : l.collision.movers)
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], m.mesh->min()[k] + m.offset[k]);
            hi[k] = std::max(hi[k], m.mesh->max()[k] + m.offset[k]);
        }
    if (lo.x > hi.x) lo = hi = {};
    l.killZ = lo.z - 5;

    // Spawn points are nodes whose name starts with "X"; Default.sce repeats their
    // position and viewing direction (third row of the transform).
    for (const original::SceneNode& n : scene.nodes) {
        if (n.name.size() < 2 || n.name[0] != 'X') continue;
        const auto& m = n.world.m;
        SpawnPoint p{n.name, origin(n) * kMetresPerUnit, facing({m[2][0], m[2][1], m[2][2]}).value_or(0.0f)};
        const MeshHit floor = l.collision.castMesh(p.position, {0, 0, -1}, 10, 0);
        if (floor.hit) p.position.z -= floor.distance;
        l.spawns.push_back(p);
    }
    if (l.spawns.empty()) {  // no marker: somewhere on the floor near the middle
        const Vec3 c = (lo + hi) * 0.5f;
        const MeshHit floor = l.collision.castMesh({c.x, c.y, hi.z + 1}, {0, 0, -1}, 1000, 0);
        l.spawns.push_back({"", {c.x, c.y, floor.hit ? hi.z + 1 - floor.distance : c.z}, 0});
    }
    return l;
}

Vec3 Level::place(int node) const { return origin(scene.nodes[std::size_t(node)]) * kMetresPerUnit; }
Level::Extent Level::extent(int node) const {
    Vec3 low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
    std::vector<Vec3> p, normals;
    for (const original::SceneMesh& m : scene.meshes) {
        if (!scene.isBelow(m.node, node)) continue;
        scene.pose(m, p, normals);
        for (const Vec3 q : p)
            for (int k = 0; k < 3; ++k) { low[k] = std::min(low[k], q[k]); high[k] = std::max(high[k], q[k]); }
    }
    if (low.x > high.x) return {place(node), 0.5f};
    return {(low + high) * (0.5f * kMetresPerUnit), length(high - low) * (0.5f * kMetresPerUnit) * 0.6f};
}
SpawnPoint Level::at(int node) const {
    const original::SceneNode& n = scene.nodes[std::size_t(node)];
    const auto& m = n.world.m;
    return {n.name, toFloor(place(node)), facing({m[2][0], m[2][1], m[2][2]}).value_or(0.0f)};
}
Vec3 Level::toFloor(Vec3 p) const {
    for (float r = 0; r <= 30; r += 1)
        for (int k = 0; k < (r > 0 ? 12 : 1); ++k) {
            const float a = float(k) * kPi / 6;
            const Vec3 q = p + Vec3{std::cos(a) * r, std::sin(a) * r, r > 0 ? 2.0f : 0.1f};
            const MeshHit floor = collision.castMesh(q, {0, 0, -1}, 10, 0);
            if (floor.hit && floor.normal.z >= TriangleMesh::kFloor && !collision.overlaps(q - Vec3{0, 0, floor.distance - 0.1f}, Capsule{0.25f, 1.1f}))
                return q - Vec3{0, 0, floor.distance};
        }
    return p;
}
SpawnPoint Level::enterAt(const original::Scenario::Entry& e) const {
    SpawnPoint p{e.name, toFloor(e.position * kMetresPerUnit), 0};
    if (const auto yaw = facing(e.direction)) {
        p.yaw = *yaw;
        return p;
    }
    // Own choice for the few that say nothing (straight up): away from the nearest way out.
    float best = 1e9f;
    for (const Logic::Exit& x : logic.exits(scene)) {
        const Vec3 d = x.at * kMetresPerUnit - p.position;
        if (const float away = std::hypot(d.x, d.y); away > 0.5f && away < best) {
            best = away;
            p.yaw = std::atan2(d.x, -d.y);
        }
    }
    return p;
}
void Level::placeMovers(bool moved) {
    for (Part& p : parts_) {
        CollisionWorld::Mover& m = (this->*p.world).movers[std::size_t(p.mover)];
        const auto node = std::size_t(m.node);
        const bool body = p.world == &Level::collision;
        m.enabled = body ? logic.solid[node] || logic.shootable[node] : logic.visible[node] && !logic.unseen[node];
        m.shotsOnly = body && !logic.solid[node];
        if (!moved || !scene.nodes[node].animated) continue;
        const Mat4& now = scene.nodes[node].world;
        const auto differs = [](const Mat4& a, const Mat4& b) {
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    if (std::fabs(a.m[i][j] - b.m[i][j]) > 1e-4f) return true;
            return false;
        };
        const auto metres = [](Mat4 a) {
            for (int j = 0; j < 3; ++j) a.m[3][j] *= kMetresPerUnit;
            return a;
        };
        if (differs(now, p.turned)) {
            p.turned = now;
            m.turn = affineInverse(metres(p.rest)) * metres(now);
            std::vector<Vec3> v = p.vertices;
            for (Vec3& q : v) q = transformPoint(q, m.turn);
            m.mesh = std::make_shared<const TriangleMesh>(std::move(v), p.triangles, Surfaces(p.triangles.size(), p.surface));
        }
        const Vec3 rest = Vec3{p.rest.m[3][0], p.rest.m[3][1], p.rest.m[3][2]} * kMetresPerUnit;
        m.offset = Vec3{now.m[3][0], now.m[3][1], now.m[3][2]} * kMetresPerUnit - transformPoint(rest, m.turn);
    }
}
void Level::step(LogicInput in, Vec3 feet, int platform, const std::vector<Slingshot::Impact>& impacts, float dt, float pointDamage) {
    for (Pickup& p : pickups)
        if (p.taken && !p.hidden && p.bonus.respawn > 0 && (p.wait -= dt) <= 0) p.taken = false;
    const auto nodeOf = [&](int mover) {
        return mover >= 0 && mover < int(collision.movers.size()) ? collision.movers[std::size_t(mover)].node : -1;
    };
    in.feet = feet * (1 / kMetresPerUnit);
    in.standingOn = nodeOf(platform);
    for (const Slingshot::Impact& i : impacts)
        if (i.enemy >= 0) in.hits.push_back({-1, i.kind, i.enemy, std::max(1, int(std::lround(i.damage / std::max(pointDamage, 0.1f))))});
        else if (const int node = nodeOf(i.mover); node >= 0) in.hits.push_back({node, i.kind});
    for (const Slingshot::Impact& i : impacts) {  // where no rule wants the shot, it leaves its own thing
        if (i.enemy >= 0 || (i.kind != ShotKind::Vince && i.kind != ShotKind::Dave)) continue;
        if (const int node = nodeOf(i.mover); node < 0 || !logic.claims(scene, node, i.kind)) traps.plant(i.kind, i.position * (1 / kMetresPerUnit));
    }
    traps.step(dt);
    for (std::size_t k = 0; k < logic.characters.size(); ++k)
        if (const Character& c = logic.characters[k]; c.alive() && traps.grips(c.position())) in.hits.push_back({-1, ShotKind::Vince, int(k), 1, true});
    in.sheltered = traps.shelters(in.feet);
    in.world = &collision;
    in.touches = [&](int node) {
        constexpr float kReach = 0.06f;
        for (const CollisionWorld::Mover& m : collision.movers)
            if (m.enabled && !m.shotsOnly && scene.isBelow(m.node, node) &&
                m.mesh->overlaps(feet - m.offset - Vec3{0, 0, kReach}, {0.28f + kReach, 1.1f + 2 * kReach}))
                return true;
        return false;
    };
    std::vector<int> lives;
    for (const Character& c : logic.characters) lives.push_back(c.shown() ? c.life() : 0);
    logic.step(scene, in, dt);
    for (std::size_t i = 0; i < lives.size(); ++i) {
        Character& c = logic.characters[i];
        if (!c.shown() || c.life() >= lives[i] || lives[i] <= 0) continue;
        const Vec3 middle = c.position() + Vec3{0, 0, (c.low() + c.high()) * 0.5f}, away = c.position() - in.feet;
        wounds.push_back({int(i), middle * kMetresPerUnit, c.life() <= 0});
        const bool shot = std::any_of(in.hits.begin(), in.hits.end(), [&](const LogicInput::Hit& h) { return h.character == int(i); });
        if (shot && knockback > 0) c.shove(normalize(Vec3{away.x, away.y, 0}) * (knockback / kMetresPerUnit));
    }
    for (original::SceneLight& l : scene.lamps)
        if (l.node >= 0) l.on = logic.visible[std::size_t(l.node)];
    placeMovers(logic.moving());
    enemies.clear();
    for (std::size_t i = 0; i < logic.characters.size(); ++i) {
        const Character& c = logic.characters[i];
        if (!c.alive()) continue;
        Enemy e;
        e.def.hitboxRadius = c.radius() * kMetresPerUnit;
        e.def.hitboxHeight = (c.high() - c.low()) * kMetresPerUnit;
        e.def.headMultiplier = 1;
        e.feet = (c.position() + Vec3{0, 0, c.low()}) * kMetresPerUnit;
        e.health = float(c.life());
        e.id = int(i);
        if (const auto s = skins_.find(e.id); s != skins_.end()) {
            e.skin = s->second.mesh;
            e.skinFeet = s->second.feet;
        }
        enemies.push_back(e);
    }
    for (const auto& [uid, shown] : logic.bonusChanges)
        for (Pickup& p : pickups)
            if (p.bonus.uid == uid) { p.taken = !shown; p.hidden = !shown; }
    logic.bonusChanges.clear();
}
void Level::animate(float alpha, float frameTime) {
    time_ += frameTime;
    if (!animated()) return;
    for (Actor& a : actors_) {
        a.time += frameTime;
        original::Pose p;
        a.set.sampleClip(a.set.clips[std::size_t(a.clip)], a.time, p);
        a.binding.apply(p, scene);
    }
    if (logic.moving()) logic.pose(scene, alpha);
    logic.poseFaces(scene);
    logic.turnHeads(scene, frameTime);
    scene.placeLamps();
}
Level::Pickup* Level::collect(Vec3 feet) {
    constexpr float kReach = 0.6f, kHeight = 1.2f;  // own values: also what his body touches
    for (Pickup& p : pickups) {
        if (p.taken) continue;
        if (p.bonus.node >= 0) p.position = place(p.bonus.node);  // some hang on something that moves
        const Vec3 nearest{feet.x, feet.y, std::clamp(p.position.z, feet.z, feet.z + kHeight)};
        if (length(p.position - feet - p.bonus.middle * kMetresPerUnit) > p.bonus.reach * kMetresPerUnit && length(p.position - nearest) > kReach) continue;
        p.taken = true;
        p.wait = p.bonus.respawn;
        logic.collected(p.bonus.uid);
        return &p;
    }
    return nullptr;
}
void Level::fitEnemies(Vec3 near, float reach) {
    skins_.clear();
    for (const Enemy& e : enemies) {
        if (length(e.feet - near) > reach) continue;
        const Character& c = logic.characters[std::size_t(e.id)];
        const auto [body, fresh] = bodies_.try_emplace(e.id);
        if (fresh)
            for (std::size_t m = 0; m < scene.meshes.size(); ++m)
                if (scene.isBelow(scene.meshes[m].node, c.root()) && !scene.nodes[std::size_t(scene.meshes[m].node)].name.starts_with("B.")) body->second.push_back(int(m));
        std::vector<Vec3> all, vertices, normals;
        std::vector<std::array<std::uint32_t, 3>> triangles;
        for (const int k : body->second) {
            const original::SceneMesh& m = scene.meshes[std::size_t(k)];
            scene.pose(m, vertices, normals);
            const auto base = std::uint32_t(all.size());
            for (const Vec3 v : vertices) all.push_back(v * kMetresPerUnit);
            for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) triangles.push_back({base + m.indices[i], base + m.indices[i + 1], base + m.indices[i + 2]});
        }
        if (!triangles.empty()) skins_[e.id] = {std::make_shared<const TriangleMesh>(std::move(all), triangles), e.feet};
    }
}
void Level::restart() {
    logic.restart(scene);
    placeMovers(true);
}
}  // namespace et
