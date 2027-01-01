#include "original/scene.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace et::original {
namespace {
constexpr std::uint32_t tagOf(int a, char b, char c, char d) {
    return std::uint32_t(a & 0xFF) | std::uint32_t(std::uint8_t(b)) << 8 | std::uint32_t(std::uint8_t(c)) << 16 |
           std::uint32_t(std::uint8_t(d)) << 24;
}
constexpr std::uint32_t kTransform = tagOf(0x11, 'x', 'f', 'r'), kVisible = tagOf(0x01, 'v', 'i', 's');
constexpr std::uint32_t kWhite = 0xFFFFFFFF;

const Bytes* dataOf(const Chunk& c, std::uint32_t tag) {
    const Chunk* f = c.find(tag);
    return f && !f->list ? &f->data : nullptr;
}
template <class T> T valueOf(const Chunk& c, std::uint32_t tag, T fallback) {
    const Bytes* d = dataOf(c, tag);
    return d && d->size() >= sizeof(T) ? Reader(*d).get<T>() : fallback;
}
void colorOf(const Chunk& c, std::uint32_t tag, float (&out)[3]) {
    if (const Bytes* d = dataOf(c, tag); d && d->size() >= 12) {
        Reader r(*d);
        for (float& f : out) f = r.f32();
    }
}
// Fixed-size records of a chunk; a missing chunk is an empty array.
template <class T> std::vector<T> arrayOf(const Chunk& c, std::uint32_t tag) {
    std::vector<T> v;
    if (const Bytes* d = dataOf(c, tag)) {
        v.resize(d->size() / sizeof(T));
        if (!v.empty()) std::memcpy(v.data(), d->data(), v.size() * sizeof(T));
    }
    return v;
}
std::vector<std::uint32_t> referencesOf(const Chunk& c, std::uint32_t tag) {
    const Bytes* d = dataOf(c, tag);
    if (!d) return {};
    Reader r(*d);
    std::vector<std::uint32_t> v(r.count(4));
    for (auto& x : v) x = r.u32();
    return v;
}

// Orig: fnx_core.dll 0x1003FBF0 FNXC_VERTEX_BUFFER::Load_Chunk ("vrtx")
struct VertexStreams {
    std::vector<Vec3> position, normal;
    std::vector<std::array<std::uint32_t, 2>> color;  // diffuse, specular
    std::vector<std::array<float, 2>> uv;             // first of eight sets
};
VertexStreams readVertices(const Bytes& d) {
    Reader r(d);
    VertexStreams s;
    const std::uint32_t flags = r.u32();
    for (auto* stream : {&s.position, &s.normal}) {
        stream->resize(r.count(16));
        for (Vec3& v : *stream) { v.x = r.f32(); v.y = r.f32(); v.z = r.f32(); r.skip(4); }
    }
    if (flags & 0x10000) {
        s.color.resize(r.count(8));
        for (auto& c : s.color) c = {r.u32(), r.u32()};
    } else {
        for (std::size_t k = 0; k < 2; ++k) {
            const std::uint32_t n = r.count(4);
            if (s.color.size() < n) s.color.resize(n, {0xFF000000u, 0});
            for (std::uint32_t i = 0; i < n; ++i) s.color[i][k] = r.u32();
        }
    }
    s.uv.resize(r.count(8));
    for (auto& t : s.uv) t = {r.f32(), r.f32()};
    return s;
}

constexpr std::uint32_t kCollisionState = fourcc("CMS\xC8");
constexpr std::uint32_t kHeroBody = 0x045108C7;  // "PCyp.mvt" in Cyprien.Sco
constexpr std::uint32_t kThingShots[] = {0x00B37FD4, 0x00B37FD5, 0x00B37FD6, 0x056B2A48};

class Builder {
public:
    Builder(const Chunk& root, Scene& s) : s_(s) { index(root); }

    void build(const Chunk& scene) {
        s_.name = scene.name();
        colorOf(scene, fourcc("$bgc"), s_.background);
        if (const Chunk* f = scene.find(fourcc("BFOG"))) {
            s_.fog.visible = valueOf<std::uint32_t>(*f, fourcc("visb"), 0) != 0;
            if (const Bytes* d = dataOf(*f, fourcc("clip")); d && d->size() >= 8) {
                Reader r(*d);
                s_.fog.start = r.f32();
                s_.fog.end = r.f32();
            }
            colorOf(*f, fourcc("colr"), s_.fog.color);
        }
        walk(scene, -1);
        for (const auto& [id, c] : byId_)  // also those that only light Cyprien
            if (c->tag == fourcc("LAMB") || c->tag == fourcc("LOMN") || c->tag == fourcc("LSPO")) lamp(*c);
        for (SceneLight& l : s_.lamps)
            if (const auto n = nodeById_.find(l.id); n != nodeById_.end()) l.node = n->second;
        s_.updateWorld();
        s_.placeLamps();
        for (const auto& [mesh, bones] : pendingBones_) resolveBones(s_.meshes[std::size_t(mesh)], bones);
        flipbooks();
        emitters(scene);
        scenaric();
        for (const auto& [emitter, id] : marks_) s_.emitters[emitter].mark = s_.findAttached(id);
        for (const auto& [collider, id] : owners_) s_.colliders[collider].owner = s_.findAttached(id);
        bonuses();
    }

private:
    std::vector<std::pair<std::size_t, std::uint32_t>> marks_;  // emitter and the id of its mark
    std::vector<std::pair<std::size_t, std::uint32_t>> owners_;  // collider and the id of its object
    // Objects are defined where they are first used, so references may point
    // anywhere in the file, also forward.
    void index(const Chunk& c) {
        for (const Chunk& k : c.children) {
            if (!k.list) continue;
            if (const std::uint32_t id = k.id()) byId_.emplace(id, &k);
            index(k);
        }
    }
    const Chunk* resolve(const Chunk& c) const {
        if (c.list) return &c;
        return lookup(c.reference());
    }
    const Chunk* lookup(std::uint32_t id) const {
        const auto i = byId_.find(id);
        return i == byId_.end() ? nullptr : i->second;
    }

    // A "CTEX" sits on a texture that something else in the game refers to.
    void scenaric() {
        for (const auto& [id, c] : byId_) {
            if (c->tag != fourcc("TEXU")) continue;
            const Chunk* custom = c->find(fourcc("cust"));
            const Chunk* entity = custom ? custom->find(fourcc("CTE\xD8")) : nullptr;
            const Bytes* uid = entity ? dataOf(*entity, fourcc("cent")) : nullptr;
            if (!uid || uid->size() < 4) continue;
            Reader r(*uid);
            const std::uint32_t key = r.u32();
            if (std::find(std::begin(kThingShots), std::end(kThingShots), key) == std::end(kThingShots)) continue;
            if (const int t = texture(id); t >= 0) s_.scenaricTextures.emplace(key, t);
        }
    }

    // A "cmap" names one of the objects it animates; the others of the same kind
    // share its texture.
    void flipbooks() {
        for (const auto& [id, c] : byId_) {
            const Chunk* map = c->find(fourcc("cmap"));
            const Chunk* state = map ? c->find(kCollisionState) : nullptr;
            if (!state || map->data.size() < 40) continue;
            const auto node = nodeByState_.find(state->list ? state->id() : state->reference());
            if (node == nodeByState_.end()) continue;
            Reader r(map->data);
            r.skip(16);
            Flipbook f;
            f.frameTime = r.f32();
            f.stepU = r.f32();
            f.stepV = r.f32();
            r.skip(8);
            f.frames = r.get<std::int32_t>();
            if (!(f.frameTime > 0 && f.stepU > 0 && f.stepU <= 1 && f.stepV > 0 && f.stepV <= 1) || f.frames < 2) continue;
            for (const SceneMesh& m : s_.meshes)
                if (m.node == node->second && !m.batches.empty()) f.texture = m.batches[0].texture;
            if (f.texture >= 0) s_.flipbooks.push_back(f);
        }
    }

    void bonuses() {
        for (const auto& [id, c] : byId_) {
            if (c->tag != fourcc("ABN\xD3")) continue;
            const Chunk* state = c->find(kCollisionState);
            const auto what = arrayOf<std::uint32_t>(*c, fourcc("abns"));
            if (!state || what.size() < 2) continue;
            const auto node = nodeByState_.find(state->list ? state->id() : state->reference());
            if (node == nodeByState_.end()) continue;
            SceneBonus b;
            b.node = node->second;
            if (const Bytes* d = dataOf(*c, fourcc("xnam")); d && d->size() >= 8)
                b.uid = Reader(std::span(*d).subspan(d->size() - 4)).u32();
            b.amount = int(what[0]);
            b.type = int(what[1]);
            if (const Bytes* d = dataOf(*c, fourcc("abn2")); d && d->size() >= 16) {
                Reader r(*d);
                if (r.u32() != 0) {
                    b.scaleFar = r.f32();
                    b.scaleNear = r.f32();
                    b.scaleDistance = r.f32();
                }
            }
            if (const Bytes* d = dataOf(*c, fourcc("abn4")); d && d->size() >= 8) {
                Reader r(*d);
                const bool returns = r.u32() != 0;
                const float seconds = r.f32();
                if (returns && (d->size() < 12 || std::int32_t(r.u32()) >= 0)) b.respawn = std::max(seconds, 0.1f);
            }
            if (const Bytes* d = dataOf(*c, fourcc("abn5")); d && d->size() >= 16) {  // Orig: EvilTwin.exe 0x00491110
                Reader r(*d);
                const float square = r.f32();
                b.reach = square == 3600 ? 100 : std::sqrt(std::max(square, 0.0f));  // the original widens 60 to 100 as well
                b.middle = {r.f32(), r.f32(), r.f32()};
            }
            s_.bonuses.push_back(b);
        }
    }

    void emitters(const Chunk& c, int node = -1) {
        for (const Chunk& k : c.children) {
            if (!k.list) continue;
            if (k.tag == fourcc("FXQP")) try { emitter(k, nodeByChunk_.contains(&k) ? nodeByChunk_.at(&k) : node); } catch (const std::exception& e) {
                s_.warnings.push_back(k.name() + ": " + e.what());
            }
            const auto known = nodeByChunk_.find(&k);
            const int at = known == nodeByChunk_.end() ? node : known->second;
            if (k.tag == fourcc("FXLT")) bolt(k, at);
            if (k.tag == fourcc("CTR\xCC")) trail(k, at);
            emitters(k, at);
        }
    }
    void trail(const Chunk& c, int node) {
        const Bytes* d = dataOf(c, fourcc("ctrl"));
        if (node < 0 || !d || d->size() < 124) return;
        SceneTrail t;
        t.id = c.id();
        t.node = node;
        Reader r(*d);
        r.skip(12);
        t.samples = std::clamp(int(r.u32()), 2, 64);
        for (int a = 0; a < 3; ++a) t.reach[a] = r.f32();
        r.skip(4);
        for (float& v : t.head) v = r.f32();
        r.skip(16);
        for (float& v : t.tail) v = r.f32();
        r.skip(48);
        t.steps = std::clamp(int(r.u32()), 1, 16);
        s_.trails.push_back(t);
    }
    void bolt(const Chunk& c, int node) {
        const auto point = [&](std::uint32_t tag, Vec3& v) {
            const Bytes* d = dataOf(c, tag);
            if (!d || d->size() < 12) return;
            Reader r(*d);
            for (int a = 0; a < 3; ++a) v[a] = r.f32();
        };
        SceneBolt b;
        b.name = c.name();
        b.node = node;
        point(tagOf(0x04, 't', 'r', 'g'), b.end);
        b.halfWidth = valueOf<float>(c, fourcc("Awdt"), b.halfWidth);
        b.amplitude = valueOf<float>(c, fourcc("Aamp"), b.amplitude);
        b.roughness = valueOf<float>(c, fourcc("Argh"), b.roughness);
        b.rate = valueOf<float>(c, fourcc("Amuf"), b.rate);
        b.welded = valueOf<std::uint32_t>(c, tagOf(0x01, 'w', 'l', 'd'), 0) != 0;
        b.curved = valueOf<std::uint32_t>(c, tagOf(0x01, 's', 'p', 'l'), 0) != 0;
        b.count = std::clamp(valueOf<std::int32_t>(c, fourcc("lcnt"), 1), 1, 16);
        const int points = std::clamp(valueOf<std::int32_t>(c, fourcc("scnt"), 33), 2, 257);
        for (b.pieces = 1; b.pieces * 2 < points; b.pieces *= 2) {}
        b.frames = std::max(valueOf<std::int32_t>(c, fourcc("tcnt"), 1), 1);
        b.srcBlend = valueOf<std::int32_t>(c, fourcc("srcb"), 2);
        b.dstBlend = valueOf<std::int32_t>(c, fourcc("dstb"), 2);
        if (const Chunk* t = c.find(fourcc("TEXU"))) b.texture = texture(t->list ? t->id() : t->reference());
        const Chunk* custom = c.find(fourcc("cust"));
        const Chunk* effect = custom ? custom->find(fourcc("CFX\xCC")) : nullptr;
        if (effect && !effect->list) effect = resolve(*effect);
        if (effect) {
            b.id = effect->id();
            if (const Bytes* d = dataOf(*effect, fourcc("cfx1")); d && d->size() >= 16) {
                Reader r(*d);
                b.flags = r.u32();
                for (int a = 0; a < 3; ++a) b.offset[a] = r.f32();
            }
            if (const Bytes* d = dataOf(*effect, fourcc("cfx2")); d && d->size() >= 8) {
                Reader r(*d);
                b.jumps = r.f32();
                b.reach = r.f32();
            }
            for (const Chunk& k : effect->children)
                if (k.tag >> 24 >= 0x80) {
                    b.target = k.list ? k.id() : k.reference();
                    const Chunk* t = resolve(k);
                    b.atHero |= t && valueOf<std::uint32_t>(*t, fourcc("cent"), 0) == kHeroBody;
                }
        }
        s_.bolts.push_back(std::move(b));
    }
    void emitter(const Chunk& c, int node) {
        const Chunk* custom = c.find(fourcc("cust"));
        const Chunk* generator = custom ? custom->find(fourcc("CGE\xCE")) : nullptr;
        const Bytes* d = generator ? dataOf(*generator, fourcc("cge4")) : nullptr;
        if (!d || d->size() < 388) return;
        SceneEmitter e;
        e.name = c.name();
        e.srcBlend = valueOf<std::int32_t>(c, fourcc("srcb"), 2);
        e.dstBlend = valueOf<std::int32_t>(c, fourcc("dstb"), 2);
        if (const Chunk* t = c.find(fourcc("TEXU"))) e.texture = texture(t->list ? t->id() : t->reference());
        const auto vec = [](Reader& r) { Vec3 v; for (int a = 0; a < 3; ++a) v[a] = r.f32(); return v; };
        Reader r(*d);
        const std::uint32_t flags = r.u32(), more = r.u32();
        e.rate = r.f32();
        e.lifetime = r.f32();
        e.maxParticles = r.get<std::int32_t>();
        r.skip(4);
        e.burst = r.get<std::int32_t>();
        e.pulseOff = r.f32();
        e.pulseOn = r.f32();
        e.freezeAge = flags & 0x40000000 ? std::max(r.f32(), 1e-3f) : (r.skip(4), 0.0f);
        const auto vec4 = [&] { const Vec3 v = vec(r); r.skip(4); return v; };
        const Vec3 placeBox = vec4();
        e.velocity = vec4();
        const Vec3 speedBox = vec4();
        e.acceleration = vec4();
        const Vec3 accelerationBox = vec4();
        if (flags & 0x400) e.accelerationSpread = accelerationBox;
        e.spin3 = vec4();
        e.spin = e.spin3.z;
        e.pivot = vec4();
        e.orbit = vec4();
        r.skip(16);  // turning of the stream itself; Orig: EvilTwin.exe 0x00438DD0
        e.radius = r.f32();
        e.damping = r.f32();
        e.bounces = flags & 0x40 ? r.get<std::int32_t>() : (r.skip(4), 0);
        r.skip(0xD0 - 0xC4);
        if (flags & 0x2000000) e.aimOffset = vec4();
        else r.skip(16);
        r.skip(0xF0 - 0xE0);
        for (std::size_t k = 0; k < 4; ++k) {
            e.sizes[k] = vec4();
            e.sizeTime[k] = r.f32();
            e.alphaTime[k] = r.f32();
            e.alpha[k] = float(r.get<std::uint8_t>()) / 255.0f;
        }
        e.sizeCurve = flags & 0x800000;
        e.alphaCurve = flags & 0x800;
        SceneEmitter::Spread place, speed;
        r.skip(4);
        speed.most = r.f32();
        r.skip(4);
        place.most = r.f32();
        const auto shape = [&] { return SceneEmitter::Spread::Shape(std::min(r.u32(), 3u)); };
        speed.shape = shape();
        place.shape = shape();
        speed.least = r.f32();
        place.least = r.f32();
        place.box = placeBox;
        speed.box = speedBox;
        if (flags & 0x80) e.placeSpread = place;
        if (flags & 0x100) e.speedSpread = speed;
        if (e.speedSpread && speed.shape == SceneEmitter::Spread::Ball) {
            e.scatterMin = speed.least;
            e.scatterMax = speed.most;
        }
        e.spinSpread3 = vec(r);
        e.spinSpread = e.spinSpread3.z;
        for (std::size_t a = 0; a < 3; ++a) {
            e.spins[a] = flags & 0x1000u << a;
            e.orbits[a] = flags & 0x400000 && flags & 0x80000u << a;
        }
        if (!e.spins[2]) e.spin = e.spinSpread = 0;
        e.randomSpin = flags & 0x8000;
        e.once = flags & 0x2;
        e.manual = flags & 0x4;
        e.finishes = flags & 0x8;
        e.ambient = flags & 0x20;
        e.pulsing = flags & 0x20000000;
        e.speedTurns = flags & 0x200;
        e.collides = flags & 0x4000000;
        e.endsOnImpact = flags & 0x8000000;
        e.passes = flags & 0x10000000;
        e.leads = flags & 0x80000000u;
        e.seeks = flags & 0x1;
        e.aims = more & 0x1;
        e.lobs = more & 0x100;
        e.placeTurns = more & 0x8;
        e.pivotShifts = more & 0x10;
        e.attracts = more & 0x40;
        e.randomSize = more & 0x80;
        e.friction = valueOf<float>(*generator, fourcc("cge5"), 0);
        if (const Bytes* a = dataOf(*generator, fourcc("cge6")); a && a->size() >= 16) {
            Reader q(*a);
            e.attraction = q.f32();
            e.attractor = vec(q);
        }
        e.collideEvery = std::max(1, valueOf<std::int32_t>(*generator, fourcc("cge8"), 1));
        // Orig: fnx_core.dll 0x100525C0
        switch (valueOf<std::uint32_t>(c, fourcc("sprf"), 0x1000) & 0x1C00) {
            case 0: e.facing = SceneEmitter::Facing::Flat; break;
            case 0x400: e.facing = SceneEmitter::Facing::AboutX; break;
            case 0x800: e.facing = SceneEmitter::Facing::AboutY; break;
            default: break;
        }
        e.id = generator->id();
        e.node = node;
        // Orig: EvilTwin.exe 0x0043C970
        std::uint32_t mark = 0;
        if (const Bytes* a = dataOf(*generator, fourcc("cge5")); a && a->size() >= 20) {
            Reader q(*a);
            q.skip(16);
            Reader own(*d);
            own.skip(348);  // has one; otherwise the mesh is what it aims at
            if (q.u32() && own.u32())
                for (const Chunk& k : generator->children)
                    if (k.tag == fourcc("CMSH") || k.tag == fourcc("CMS\xC8")) mark = k.list ? k.id() : k.reference();
        }
        if (mark && e.lifetime > 0) marks_.emplace_back(s_.emitters.size(), mark);
        if (e.lifetime > 0 && (e.maxParticles > 0 || mark)) s_.emitters.push_back(std::move(e));
    }

    static bool isNode(std::uint32_t t) {
        return t == fourcc("NODE") || t == fourcc("MESH") || t == fourcc("MESK") || t == fourcc("PRUN") ||
               t == fourcc("CAME") || t == fourcc("LAMB") || t == fourcc("LOMN") || t == fourcc("LSPO") ||
               t == fourcc("SONO") ||                            // where a sound comes from
               t == fourcc("FXQP") || t == fourcc("FXLT");       // particles, lightning
    }
    void walk(const Chunk& c, int parent) {
        for (const Chunk& child : c.children) {
            // A section is often defined inside the portals ("SCLK") of another one,
            // and only referred to in the list of the scene.
            // The same goes for an object that a lamp set or an animation names first.
            const bool placed = c.tag != fourcc("cust") && isNode(child.tag);
            const Chunk* found = child.tag == fourcc("SECT") || placed ? resolve(child) : &child;
            if (!found || !found->list || (isNode(found->tag) && nodeByChunk_.contains(found))) continue;
            const Chunk& k = *found;
            if (k.tag == fourcc("SECT") && !sections_.insert(&k).second) continue;
            if (k.tag == fourcc("SECT")) zone(k, parent);
            if (isNode(k.tag)) node(k, parent);
            else if (k.tag == fourcc("SECT") || k.tag == fourcc("BSP ") || k.tag == fourcc("cust") ||
                     (k.tag & 0xFFFFFF) == (fourcc("CCA ") & 0xFFFFFF))
                walk(k, parent);
        }
    }
    void zone(const Chunk& c, int parent) {
        const Chunk* custom = c.find(fourcc("cust"));
        const Chunk* trigger = custom ? custom->find(fourcc("CTR\xC7")) : nullptr;
        const Chunk* tree = c.find(fourcc("BSP "));
        const Bytes* d = tree && tree->list ? dataOf(*tree, fourcc("root")) : nullptr;
        if (!trigger || !d) return;
        SceneZone z;
        z.id = trigger->list ? trigger->id() : trigger->reference();
        z.name = c.name();
        z.node = parent;
        if (const Bytes* s = dataOf(c, fourcc("sphr")); s && s->size() >= 20) {
            Reader r(*s);
            for (int a = 0; a < 3; ++a) z.centre[a] = r.f32();
            r.skip(4);
            z.radius = r.f32();
        }
        // Records of 24 bytes, a node before its front and then its back child:
        // plane, 0, 3 for a node; 16 unused bytes and 1 (inside) or 2 (outside) for a leaf.
        Reader r(*d);
        const auto read = [&](const auto& self, int depth) -> int {
            if (depth > 256) throw std::runtime_error("zone too deep");
            SceneZone::Split s{};
            for (int a = 0; a < 3; ++a) s.normal[a] = r.f32();
            s.distance = r.f32();
            const std::uint32_t kind = r.u32();
            r.skip(4);
            if (kind != 0) return kind == 1 ? SceneZone::kInside : SceneZone::kOutside;
            const int at = int(z.splits.size());
            z.splits.push_back(s);
            const int front = self(self, depth + 1), back = self(self, depth + 1);
            z.splits[std::size_t(at)].front = front;
            z.splits[std::size_t(at)].back = back;
            return at;
        };
        try {
            read(read, 0);
            if (!z.splits.empty()) s_.zones.push_back(std::move(z));
        } catch (const std::exception& e) {
            s_.warnings.push_back(c.name() + ": " + e.what());
        }
    }
    // Child transforms are relative to the parent.
    void node(const Chunk& c, int parent) {
        SceneNode n;
        n.name = c.name();
        n.id = c.id();
        n.parent = parent;
        n.visible = valueOf<std::int32_t>(c, kVisible, 1) > 0;  // Orig: fnx_core.dll 0x1000CAD0 Is_Visible
        n.user = n.local = n.pivot = Mat4::identity();
        if (const Bytes* d = dataOf(c, fourcc("usrm")); d && d->size() >= 64) {
            Reader r(*d);
            for (auto& row : n.user.m)
                for (float& f : row) f = r.f32();
            for (int i = 0; i < 4; ++i) n.user.m[i][3] = i == 3 ? 1.0f : 0.0f;
            n.hasUser = true;
        }
        if (const Bytes* d = dataOf(c, fourcc("pvot")); d && d->size() >= 64) {
            Reader r(*d);
            for (auto& row : n.pivot.m)
                for (float& f : row) f = r.f32();
        }
        if (const Bytes* d = dataOf(c, kTransform); d && d->size() >= 64) {
            Reader r(*d);
            for (auto& row : n.local.m)
                for (float& f : row) f = r.f32();
            for (int i = 0; i < 4; ++i) n.local.m[i][3] = i == 3 ? 1.0f : 0.0f;
            // Some shadows were saved without a proper place.
            for (const auto& row : n.local.m)
                if (!std::all_of(std::begin(row), std::end(row), [](float v) { return std::isfinite(v); })) { n.local = Mat4::identity(); break; }
            if (r.left() >= 4) n.billboard = r.u32() & 0x1000;  // set on all pick-ups, on nothing else
        }
        if (const Chunk* f = c.find(fourcc("Afov")); f && !f->list && f->data.size() >= 4) n.fov = Reader(f->data).f32();
        const int self = int(s_.nodes.size());
        if (n.id) nodeById_.emplace(n.id, self);
        nodeByChunk_.emplace(&c, self);
        s_.nodes.push_back(std::move(n));
        if (const Chunk* custom = c.find(fourcc("cust")))
            for (const Chunk& k : custom->children)
                if (k.tag >> 24 >= 0x80) {
                    const std::uint32_t id = k.list ? k.id() : k.reference();
                    if (id) s_.attachments.emplace_back(id, self);
                    if (k.tag == kCollisionState) nodeByState_.emplace(id, self);
                }
        for (const Chunk& k : c.children) {
            try {
                geometry(k, c, self);
            } catch (const std::exception& e) {
                s_.warnings.push_back(c.name() + "/" + tagName(k.tag) + ": " + e.what());
            }
        }
        walk(c, self);
    }
    void geometry(const Chunk& ref, const Chunk& owner, int node) {
        const std::uint32_t t = ref.tag;
        if (t != fourcc("STGM") && t != fourcc("PRIM") && t != fourcc("SKIM") && t != fourcc("CXGM") &&
            t != fourcc("MTGM") && t != fourcc("CSTC") && !isObjectCollision(t))
            return;
        const Chunk* g = resolve(ref);
        if (!g) return;
        SceneMesh m;
        m.node = node;
        m.lights = lightsOf(owner);
        if (const Chunk* custom = owner.find(fourcc("cust")))
            for (const Chunk& k : custom->children)
                if (k.tag == kCollisionState)
                    if (const Chunk* state = resolve(k)) m.bakedLights = lightsOf(*state);
        if (t == fourcc("STGM")) staticGeometry(*g, m);
        else if (t == fourcc("CXGM")) complexGeometry(*g, m);
        else if (t == fourcc("CSTC")) return collision(*g, node);
        else if (isObjectCollision(t)) return objectCollision(*g, owner, node);
        else if (t == fourcc("MTGM")) {  // several in one
            for (const Chunk& part : g->children)
                if (const Chunk* p = part.tag == fourcc("PRIM") ? resolve(part) : nullptr) primitives(*p, m);
        }
        else {
            primitives(*g, m);
            if (t == fourcc("SKIM")) skin(*g, owner);
        }
        std::erase_if(m.batches, [](const SceneBatch& b) { return b.count == 0; });
        if (m.batches.empty()) {
            if (t == fourcc("SKIM")) pendingBones_.pop_back();
            return;
        }
        s_.meshes.push_back(std::move(m));
    }

    // The lights of an object: its own set for moving lights, and the set that the
    // original's editor used to precompute the colours (below "cust").
    std::vector<int> lightsOf(const Chunk& holder) {
        std::vector<int> out;
        const Chunk* set = holder.find(fourcc("LSET"));
        set = set ? resolve(*set) : nullptr;
        if (!set) return out;
        for (const Chunk& k : set->children) {
            if (k.tag != fourcc("LAMB") && k.tag != fourcc("LOMN") && k.tag != fourcc("LSPO")) continue;
            if (const Chunk* c = resolve(k)) out.push_back(lamp(*c));
        }
        return out;
    }
    int lamp(const Chunk& c) {
        const auto [i, fresh] = lampByChunk_.emplace(&c, int(s_.lamps.size()));
        if (fresh) s_.lamps.push_back(light(c));
        return i->second;
    }
    static SceneLight light(const Chunk& c) {
        SceneLight l;
        l.kind = c.tag == fourcc("LAMB") ? SceneLight::Kind::Ambient
                 : c.tag == fourcc("LSPO") ? SceneLight::Kind::Spot : SceneLight::Kind::Omni;
        std::fill(l.color, l.color + 3, 180.0f / 255);  // Orig: fnx_core.dll 0x10007B20
        colorOf(c, fourcc("$col"), l.color);
        l.strength = valueOf<float>(c, fourcc("Amul"), 1);
        l.id = c.id();
        l.on = valueOf<std::int32_t>(c, kVisible, 1) > 0;
        if (const Chunk* custom = c.find(fourcc("cust")))
            for (const Chunk& k : custom->children)
                if (k.list)  // two lists of objects, each after its length
                    for (const std::uint32_t uid : arrayOf<std::uint32_t>(k, fourcc("camb"))) l.onHero |= uid == kHeroBody;
        if (const Bytes* d = dataOf(c, kTransform); d && d->size() >= 64) {
            Reader r(*d);
            r.skip(32);
            for (int a = 0; a < 3; ++a) l.direction[a] = -r.f32();  // it shines along its negative Z axis
            r.skip(4);
            for (int a = 0; a < 3; ++a) l.position[a] = r.f32();
        }
        // What the file leaves out has these values. Orig: fnx_core.dll 0x10007D20, 0x10009670, 0x100096A0
        const std::uint32_t flags = valueOf<std::uint32_t>(c, fourcc("lflg"), 0);
        l.grows = flags & 1;
        l.fades = flags & 2;
        l.growStart = valueOf<float>(c, fourcc("Aans"), 0);
        l.growEnd = valueOf<float>(c, fourcc("Aane"), 40);
        l.fadeStart = valueOf<float>(c, fourcc("Aafs"), 80);
        l.fadeEnd = valueOf<float>(c, fourcc("Aafe"), 200);
        l.cosInner = valueOf<float>(c, fourcc("Ahot"), std::cos(radians(21.5f)));
        l.cosOuter = valueOf<float>(c, fourcc("Afal"), std::cos(radians(22.5f)));
        return l;
    }

    int texture(std::uint32_t id) {
        if (id == 0) return -1;
        const auto [i, fresh] = textureById_.emplace(id, -1);
        if (!fresh) return i->second;
        const Chunk* c = lookup(id);
        if (!c || c->tag != fourcc("TEXU")) return -1;
        const Chunk* image = c->find(fourcc("IMAG"));
        image = image ? resolve(*image) : nullptr;
        const Bytes* info = image ? dataOf(*image, fourcc("info")) : nullptr;
        const Bytes* pixels = image ? dataOf(*image, fourcc("bufr")) : nullptr;
        if (!info || !pixels || info->size() < 16) return -1;
        SceneTexture t;
        t.name = image->name().empty() ? c->name() : image->name();
        t.addressU = std::clamp(valueOf<std::int32_t>(*c, fourcc("tadu"), 1), 1, 3);
        t.addressV = std::clamp(valueOf<std::int32_t>(*c, fourcc("tadv"), 1), 1, 3);
        Reader r(*info);
        const std::uint32_t format = r.u32();
        t.width = r.u32();
        t.height = r.u32();
        const std::uint32_t levels = r.u32();
        t.format = format == fourcc("DXT1") ? SceneTexture::Format::Bc1
                   : format == fourcc("DXT5") ? SceneTexture::Format::Bc3 : SceneTexture::Format::Rgba;
        const bool opaque = format == fourcc("RGB "), raw = opaque || format == fourcc("RGBA") || format == fourcc("RGBP");
        if ((format != fourcc("DXT1") && format != fourcc("DXT5") && !raw) ||
            t.width == 0 || t.height == 0 || t.width > 8192 || t.height > 8192) {
            s_.warnings.push_back(t.name + ": unsupported texture format " + tagName(format));
            return -1;
        }
        // "mip_" holds size, offset per level. Keep the levels that are complete.
        std::vector<std::array<std::uint32_t, 2>> table = arrayOf<std::array<std::uint32_t, 2>>(*image, fourcc("mip_"));
        if (table.empty()) table.push_back({std::uint32_t(pixels->size()), 0});
        for (std::uint32_t l = 0; l < std::min<std::size_t>(std::max(levels, 1u), table.size()); ++l) {
            const std::uint32_t w = std::max(t.width >> l, 1u), h = std::max(t.height >> l, 1u);
            const std::uint32_t need = t.format == SceneTexture::Format::Rgba
                                           ? w * h * 4
                                           : ((w + 3) / 4) * ((h + 3) / 4) * (t.format == SceneTexture::Format::Bc1 ? 8 : 16);
            const std::uint32_t offset = table[l][1];
            if (offset > pixels->size() || need > pixels->size() - offset) break;
            t.levels.push_back({offset, need});
        }
        if (t.levels.empty()) {
            s_.warnings.push_back(t.name + ": texture data is incomplete");
            return -1;
        }
        t.pixels = *pixels;
        if (opaque)  // 4 bytes per pixel as well; the last one has no meaning
            for (std::size_t k = 3; k < t.pixels.size(); k += 4) t.pixels[k] = 0xFF;
        s_.textures.push_back(std::move(t));
        return i->second = int(s_.textures.size()) - 1;
    }
    int material(std::uint32_t id) {
        if (id == 0) return -1;
        const auto [i, fresh] = materialById_.emplace(id, -1);
        if (!fresh) return i->second;
        const Chunk* c = lookup(id);
        if (!c || c->tag != fourcc("MATL")) return -1;
        SceneMaterial m;
        m.name = c->name();
        m.type = valueOf<std::uint32_t>(*c, fourcc("type"), 0);
        m.opacity = valueOf<float>(*c, fourcc("Aopa"), 1.0f);
        colorOf(*c, fourcc("$dif"), m.diffuse);
        s_.materials.push_back(std::move(m));
        return i->second = int(s_.materials.size()) - 1;
    }

    // Final vertex colours for a material.
    // Orig: fnx_core.dll 0x10022DA0 FNXC_MATERIAL::Process_Color
    std::array<std::uint32_t, 2> shade(int material, std::array<std::uint32_t, 2> c) const {
        if (material < 0) return {c[0], c[1]};
        const SceneMaterial& m = s_.materials[std::size_t(material)];
        const bool lit = m.type & SceneMaterial::kLit, textured = m.type & SceneMaterial::kTextured;
        const auto byte = [](float f) { return std::uint32_t(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
        std::uint32_t rgb = lit ? c[0] & 0xFFFFFF : 0xFFFFFF;
        if (!textured) {
            const std::uint32_t in = rgb;
            rgb = 0;
            for (int k = 0; k < 3; ++k)
                rgb |= byte(float(in >> (16 - 8 * k) & 255) / 255.0f * m.diffuse[k]) << (16 - 8 * k);
        }
        return {rgb | byte(float(c[0] >> 24) / 255.0f * m.opacity) << 24, lit ? c[1] & 0xFFFFFF : 0};
    }

    // Appends triangles and splits vertices per (position, uv, material).
    struct Emitter {
        Builder& b;
        SceneMesh& m;
        const VertexStreams& s;
        std::map<std::array<std::uint32_t, 3>, std::uint32_t> seen;
        SceneBatch state;

        void begin() {
            if (m.batches.empty() || !sameState(m.batches.back())) {
                state.first = std::uint32_t(m.indices.size());
                state.count = 0;
                m.batches.push_back(state);
            }
        }
        bool sameState(const SceneBatch& o) const {
            return o.material == state.material && o.texture == state.texture && o.srcBlend == state.srcBlend &&
                   o.dstBlend == state.dstBlend;
        }
        std::uint32_t vertex(std::uint32_t p, std::uint32_t t) {
            if (p >= s.position.size()) throw std::runtime_error("vertex index out of range");
            const auto [i, fresh] = seen.emplace(std::array{p, t, std::uint32_t(state.material + 1)},
                                                 std::uint32_t(m.vertices.size()));
            if (fresh) {
                SceneVertex v;
                v.position = s.position[p];
                if (p < s.normal.size()) v.normal = s.normal[p];
                if (t < s.uv.size()) { v.u = s.uv[t][0]; v.v = s.uv[t][1]; }
                const auto c = b.shade(state.material, p < s.color.size() ? s.color[p]
                                                                          : std::array<std::uint32_t, 2>{kWhite, 0});
                v.color = c[0];
                v.specular = c[1];
                const SceneMaterial* q = state.material < 0 ? nullptr : &b.s_.materials[std::size_t(state.material)];
                for (int k = 0; q && k < 3; ++k)
                    v.takes[k] = !(q->type & SceneMaterial::kLit) ? 0 : q->type & SceneMaterial::kTextured ? 1 : q->diffuse[k];
                m.coloured |= p < s.color.size();
                m.vertices.push_back(v);
                source.push_back(p);
                m.sources.push_back({p, t});
            }
            return i->second;
        }
        void triangle(std::array<std::uint32_t, 2> a, std::array<std::uint32_t, 2> c, std::array<std::uint32_t, 2> d) {
            begin();
            for (const auto& k : {a, c, d}) m.indices.push_back(vertex(k[0], k[1]));
            m.batches.back().count += 3;
        }
        std::vector<std::uint32_t> source;  // original vertex per emitted vertex
    };

    // Level geometry: a command list that draws vertex blocks, each block split in
    // clusters by a small tree. Orig: fnx_core.dll 0x1003EAA0, fnx_dx7.dll 0x10009470
    void staticGeometry(const Chunk& g, SceneMesh& m) {
        std::vector<const Chunk*> blocks;
        for (const Chunk& k : g.children)
            if (k.list && k.tag == fourcc("data")) blocks.push_back(&k);
        const auto materials = referencesOf(g, fourcc("matl")), textures = referencesOf(g, fourcc("text"));
        const auto blends = arrayOf<std::array<std::uint16_t, 2>>(g, fourcc("blnd"));
        const Bytes* commands = dataOf(g, fourcc("comd"));
        if (!commands) return;
        SceneBatch state;
        for (Reader r(*commands); r.left() >= 20;) {
            r.skip(16);  // bounding sphere
            // Bits 0-1 are the operation, bits 2-15 how many bytes to skip when
            // the sphere is out of view, bits 16-31 the argument.
            const std::uint32_t cmd = r.u32(), op = cmd & 3, arg = cmd >> 16;
            switch (op) {
                case 0:
                    state.material = arg < materials.size() ? material(materials[arg]) : -1;
                    break;
                case 1:
                    state.texture = arg < textures.size() ? texture(textures[arg]) : -1;
                    break;
                case 2:
                    if (arg < blends.size()) { state.srcBlend = blends[arg][0]; state.dstBlend = blends[arg][1]; }
                    break;
                default:
                    if (arg < blocks.size()) staticBlock(*blocks[arg], m, state);
                    break;
            }
        }
    }
    void staticBlock(const Chunk& block, SceneMesh& m, const SceneBatch& state) {
        const Chunk* buffer = block.find(fourcc("VRTX"));
        buffer = buffer ? resolve(*buffer) : nullptr;
        const Bytes* raw = buffer ? dataOf(*buffer, fourcc("vrtx")) : nullptr;
        if (!raw) return;
        const VertexStreams streams = readVertices(*raw);
        Emitter e{*this, m, streams, {}, state, {}};
        const auto tree = arrayOf<std::uint32_t>(block, fourcc("tree"));
        for (std::size_t i = 0; i < tree.size();) {
            const std::uint32_t type = tree[i] & 7;
            if (type == 5) { i += 1; continue; }
            if (type == 4) { i += 2; continue; }
            if (type > 5 || i + 1 >= tree.size()) throw std::runtime_error("bad cluster tree");
            const std::uint32_t first = tree[i + 1] & 0xFFFF, count = tree[i + 1] >> 16;
            const auto at = [&](std::uint32_t k) { return std::array{first + k, first + k}; };
            if (type & 1)
                for (std::uint32_t k = 0; k + 2 < count; k += 3) e.triangle(at(k), at(k + 1), at(k + 2));
            else
                for (std::uint32_t k = 0; k + 2 < count; ++k)
                    k & 1 ? e.triangle(at(k + 1), at(k), at(k + 2)) : e.triangle(at(k), at(k + 1), at(k + 2));
            i += type >= 2 ? 9 : 8;
        }
    }

    // Objects and characters. Orig: fnx_core.dll FNXC_PRIMITIVE_GEOM ("face", "indx")
    void primitives(const Chunk& g, SceneMesh& m) {
        const Bytes* raw = dataOf(g, fourcc("vrtx"));
        if (!raw) return;
        const VertexStreams streams = readVertices(*raw);
        const auto pairs = arrayOf<std::array<std::uint16_t, 2>>(g, fourcc("indx"));
        const auto commands = arrayOf<std::array<std::uint32_t, 2>>(g, fourcc("face"));
        Emitter e{*this, m, streams, {}, {}, {}};
        std::size_t at = 0;
        const auto pair = [&](std::size_t i) -> std::array<std::uint32_t, 2> {
            if (i >= pairs.size()) throw std::runtime_error("face index out of range");
            return {pairs[i][0], pairs[i][1]};
        };
        const auto strip = [&](std::size_t from, std::size_t n) {
            for (std::size_t k = 0; k + 2 < n; ++k)
                k & 1 ? e.triangle(pair(from + k + 1), pair(from + k), pair(from + k + 2))
                      : e.triangle(pair(from + k), pair(from + k + 1), pair(from + k + 2));
        };
        for (const auto& [op, arg] : commands) {
            if (op == 0x90) e.state.material = material(arg);
            else if ((op & 0xFFFF) == 0x80) { if (op >> 16 == 0) e.state.texture = texture(arg); }  // first stage
            else if (op == 0x1000) { e.state.srcBlend = int(arg & 0xFFFF); e.state.dstBlend = int(arg >> 16); }
            else if (op == 0x04) {
                for (std::uint32_t k = 0; k + 2 < arg; k += 3)
                    e.triangle(pair(at + k), pair(at + k + 1), pair(at + k + 2));
                at += arg;
            } else if (op == 0x10) {  // quads, stored in strip order
                for (std::uint32_t k = 0; k + 3 < arg; k += 4) strip(at + k, 4);
                at += arg;
            } else if (op == 0x05) {  // strips, each preceded by its length
                for (std::uint32_t k = 0; k < arg; ++k) {
                    const std::size_t n = pair(at)[0];
                    strip(at + 1, n);
                    at += n + 1;
                }
            } else {
                throw std::runtime_error("unknown face command " + std::to_string(op));
            }
        }
        lastSource_ = std::move(e.source);
    }
    // Orig: fnx_core.dll FNXC_COMPLEX_GEOM ("face": 256 bytes per triangle)
    void complexGeometry(const Chunk& g, SceneMesh& m) {
        const Bytes* raw = dataOf(g, fourcc("vrtx"));
        const Bytes* faces = dataOf(g, fourcc("face"));
        if (!raw || !faces) return;
        const VertexStreams streams = readVertices(*raw);
        Emitter e{*this, m, streams, {}, {}, {}};
        for (std::size_t i = 0; i + 256 <= faces->size(); i += 256) {
            const auto field = [&](std::size_t at) { return Reader(std::span(*faces).subspan(i + at)); };
            e.state.material = material(field(0).u32());
            e.state.texture = texture(field(4).u32());
            e.state.srcBlend = int(field(112).u32());
            e.state.dstBlend = int(field(144).u32());
            std::array<std::array<std::uint32_t, 2>, 3> v;
            Reader p = field(56), t = field(64);
            for (auto& k : v) k = {p.u16(), t.u16()};
            e.triangle(v[0], v[1], v[2]);
        }
    }
    // "limb": 5 floats bounds, first vertex, vertex count; one per entry of "bone".
    void skin(const Chunk& g, const Chunk& owner) {
        std::vector<std::uint32_t> bones;
        if (const Chunk* list = owner.find(fourcc("bone")))
            for (const Chunk& k : list->children)
                if (k.tag != fourcc("def~") && k.tag != fourcc("def!")) bones.push_back(k.list ? k.id() : k.reference());
        std::map<std::uint32_t, std::uint32_t> starts;  // first vertex -> bone id
        std::uint32_t limb = 0;
        if (const Bytes* d = dataOf(g, fourcc("limb")))
            for (Reader r(*d); r.left() >= 28; ++limb) {
                r.skip(20);
                const std::uint32_t first = r.u32(), count = r.u32();
                if (count && limb < bones.size()) starts[first] = bones[limb];
            }
        std::vector<std::uint32_t> perVertex;
        for (const std::uint32_t v : lastSource_) {
            const auto i = starts.upper_bound(v);
            perVertex.push_back(i == starts.begin() ? 0 : std::prev(i)->second);
        }
        pendingBones_.emplace_back(int(s_.meshes.size()), std::move(perVertex));
    }
    void resolveBones(SceneMesh& m, const std::vector<std::uint32_t>& ids) {
        for (const std::uint32_t id : ids) {
            const auto i = nodeById_.find(id);
            m.bones.push_back(i == nodeById_.end() ? m.node : i->second);
        }
    }

    // Level collision ("CSTC"): faces are 3 vertices and a plane, all 32-bit. "pgix" tells per face
    // which of the objects ("CMS\xC8", from 1) it is part of; many of those do not collide.
    void collision(const Chunk& g, int node) {
        SceneCollider c;
        c.node = node;
        for (const auto& v : arrayOf<std::array<float, 4>>(g, fourcc("vrtx"))) c.vertices.push_back({v[0], v[1], v[2]});
        std::vector<const Chunk*> parts;
        for (const Chunk& k : g.children)
            if (k.tag == fourcc("CMS\xC8")) parts.push_back(resolve(k));
        const auto part = arrayOf<std::uint32_t>(g, fourcc("pgix"));
        std::map<std::uint32_t, SceneCollider> split;
        std::size_t i = 0;
        for (const auto& f : arrayOf<std::array<std::uint32_t, 4>>(g, fourcc("face"))) {
            const std::uint32_t p = i < part.size() && part[i] <= parts.size() ? part[i] : 0;
            split[p].triangles.push_back({f[0], f[1], f[2]});
            ++i;
        }
        for (auto& [p, own] : split) {
            std::map<std::uint32_t, std::uint32_t> used;
            for (auto& t : own.triangles)
                for (std::uint32_t& v : t) {
                    if (v >= c.vertices.size()) throw std::runtime_error("collision index out of range");
                    const auto [k, fresh] = used.emplace(v, std::uint32_t(own.vertices.size()));
                    if (fresh) own.vertices.push_back(c.vertices[v]);
                    v = k->second;
                }
            own.node = node;
            if (const Chunk* o = p ? parts[p - 1] : nullptr) {
                own.solid = collides(*o);
                own.volume = volume(*o);
                own.box = own.triangles.size() == 12 && bare(*o);
                own.climb = climbs(*o);
                own.soft = soft(*o);
                owners_.emplace_back(s_.colliders.size(), o->id());
            }
            add(std::move(own));
        }
    }
    static bool isObjectCollision(std::uint32_t t) {
        return t == fourcc("CLST") || t == fourcc("CLSC") || t == fourcc("CLMS") || t == fourcc("CLMO");
    }
    // Orig: 0x00420870 (and 0x004208B0, 0x0041D8C0): whether something that moves is stopped by a face
    // of this object: it has to be "Collisionnable" and not be of the material that lets all through.
    static bool collides(const Chunk& state) {
        const Bytes* material = dataOf(state, fourcc("nco3"));
        return valueOf<std::uint32_t>(state, fourcc("ncol"), 1) != 0 && !(material && material->size() >= 8 && Reader(std::span(*material).subspan(4)).u32() == 21000);
    }
    // Faces with "nco2" (0, 0, 1 unless said otherwise) and the first of "nco3" (1) all off: such are
    // the blocks around some ways to another level. The original has filters that pass them
    // (0x00415CD0 reads the third of "nco2", 0x00435110 the first of "nco3"); which one it uses for
    // Cyprien has not been traced. See Level::load.
    static bool volume(const Chunk& state) {
        const Bytes* sides = dataOf(state, fourcc("nco2"));
        const Bytes* material = dataOf(state, fourcc("nco3"));
        if (!sides || sides->size() < 12 || !material || material->size() < 4) return false;
        // With "nco9" filled in they are something else, and stay.
        const Bytes* other = dataOf(state, fourcc("nco9"));
        if (other && std::any_of(other->begin(), other->end(), [](auto x) { return x != decltype(x){}; })) return false;
        Reader s(*sides);
        const std::uint32_t a = s.u32(), b = s.u32(), c = s.u32();
        return a == 0 && b == 0 && c == 0 && Reader(*material).u32() == 0;
    }
    // The first of "nco3" off and nothing in "nco9". See Level::load.
    static bool bare(const Chunk& state) {
        const Bytes* material = dataOf(state, fourcc("nco3"));
        const Bytes* other = dataOf(state, fourcc("nco9"));
        if (!material || material->size() < 4 || Reader(*material).u32() != 0) return false;
        return !other || std::all_of(other->begin(), other->end(), [](auto x) { return x == decltype(x){}; });
    }
    // Orig: 0x004213D0: 1 climbs like a ladder (2: a pole, which no level has).
    static bool climbs(const Chunk& state) { return (valueOf<std::uint32_t>(state, fourcc("nco4"), 0) & 0xFFFF) == 1; }
    // Orig: 0x00422280
    static bool soft(const Chunk& state) { return (valueOf<std::uint32_t>(state, fourcc("nco4"), 0) & 0x10000) != 0; }
    // Object collision (e.g. lifts and doors): 3 16-bit vertices + padding. The kinds differ in
    // where their vertices are: their own, those before scaling, or those of the visible shape.
    void objectCollision(const Chunk& g, const Chunk& owner, int node) {
        SceneCollider c;
        if (const Chunk* extra = owner.find(fourcc("cust")))
            for (const Chunk& k : extra->children)
                if (k.list) {
                    if (!collides(k)) c.solid = false;
                    c.climb |= climbs(k);
                    c.soft |= soft(k);
                }
        c.node = node;
        c.moving = true;
        for (const std::uint32_t tag : {fourcc("dvtx"), fourcc("svtx")})
            for (const auto& v : arrayOf<std::array<float, 4>>(g, tag)) c.vertices.push_back({v[0], v[1], v[2]});
        for (const Chunk& k : g.children)
            if (k.tag == fourcc("PRIM") || k.tag == fourcc("CXGM"))
                if (const Chunk* shape = resolve(k))
                    if (const Bytes* raw = dataOf(*shape, fourcc("vrtx"))) c.vertices = readVertices(*raw).position;
        for (const auto& f : arrayOf<std::array<std::uint16_t, 4>>(g, fourcc("face"))) c.triangles.push_back({f[0], f[1], f[2]});
        add(std::move(c));
    }
    void add(SceneCollider c) {
        for (const auto& t : c.triangles)
            for (const std::uint32_t v : t)
                if (v >= c.vertices.size()) throw std::runtime_error("collision index out of range");
        if (!c.triangles.empty()) s_.colliders.push_back(std::move(c));
    }

    Scene& s_;
    std::map<std::uint32_t, const Chunk*> byId_;
    std::set<const Chunk*> sections_;  // already placed
    std::map<std::uint32_t, int> textureById_, materialById_, nodeById_;
    std::map<const Chunk*, int> nodeByChunk_, lampByChunk_;
    std::map<std::uint32_t, int> nodeByState_;  // "CMS" object to its node
    std::vector<std::uint32_t> lastSource_;
    std::vector<std::pair<int, std::vector<std::uint32_t>>> pendingBones_;
};
}  // namespace

Vec3 lightAt(const std::vector<SceneLight>& lights, Vec3 position, Vec3 normal) {
    Vec3 sum;
    for (const SceneLight& l : lights) {
        if (!l.on) continue;
        float f = l.strength;
        if (l.kind != SceneLight::Kind::Ambient) {
            const Vec3 to = l.position - position;
            const float distance = std::max(length(to), 1e-4f);
            f *= std::max(dot(to, normal) / distance, 0.0f);
            // Both run with the square of the distance. Orig: fnx_core.dll 0x10007E60, 0x100083E0, 0x10009D60
            const auto part = [&](float start, float end) {
                const float span = end * end - start * start;
                return span > 1e-3f ? std::clamp((distance * distance - start * start) / span, 0.0f, 1.0f) : float(distance > end);
            };
            if (l.grows) f *= part(l.growStart, l.growEnd);
            if (l.fades) f *= 1 - part(l.fadeStart, l.fadeEnd);
            if (l.kind == SceneLight::Kind::Spot)
                f *= std::clamp((-dot(to, l.direction) / distance - l.cosOuter) / std::max(l.cosInner - l.cosOuter, 1e-3f), 0.0f, 1.0f);
        }
        sum = sum + Vec3{l.color[0], l.color[1], l.color[2]} * f;
    }
    return sum;
}
SceneLight seenFrom(SceneLight light, const Mat4& object) {
    const auto& m = object.m;
    const Vec3 to = light.position - Vec3{m[3][0], m[3][1], m[3][2]}, d = light.direction;
    for (int a = 0; a < 3; ++a) {
        const Vec3 row{m[a][0], m[a][1], m[a][2]};
        light.position[a] = dot(to, row);
        light.direction[a] = dot(d, row);
    }
    return light;
}
void lightVertex(Vec3 light, std::uint32_t& color, std::uint32_t& specular) {
    std::uint32_t c = color & 0xFF000000, s = specular & 0xFF000000;
    for (int a = 0; a < 3; ++a) {
        const int shift = 16 - 8 * a;
        float first = float(color >> shift & 255) / 255 + light[a], second = float(specular >> shift & 255) / 255;
        if (first > 1) {
            second = std::min(second + first - 1, 1.0f);
            first = 1;
        } else if (first < 0) {
            first = std::max(first + second, 0.0f);
            second = 0;
        }
        c |= std::uint32_t(std::min(first, 1.0f) * 255 + 0.5f) << shift;
        s |= std::uint32_t(second * 255 + 0.5f) << shift;
    }
    color = c;
    specular = s;
}
void Scene::placeLamps() {
    for (SceneLight& l : lamps) {
        if (l.node < 0) continue;
        const auto& m = nodes[std::size_t(l.node)].world.m;
        l.position = {m[3][0], m[3][1], m[3][2]};
        l.direction = -Vec3{m[2][0], m[2][1], m[2][2]};
    }
}

bool SceneZone::contains(Vec3 p) const {
    int at = splits.empty() ? kOutside : 0;
    while (at >= 0) {
        const Split& s = splits[std::size_t(at)];
        at = dot(s.normal, p) + s.distance >= 0 ? s.front : s.back;
    }
    return at == kInside;
}
int Scene::findAttached(std::uint32_t id) const {
    for (const auto& [a, node] : attachments)
        if (a == id) return node;
    return -1;
}
int Scene::findNode(std::string_view n) const {
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].name == n) return int(i);
    return -1;
}
void Scene::updateWorld() {
    for (SceneNode& n : nodes) {
        if (n.parent >= 0) n.animated |= nodes[std::size_t(n.parent)].animated;
        n.world = n.parent >= 0 ? n.user * n.local * nodes[std::size_t(n.parent)].world : n.user * n.local;
    }
}
void Scene::pose(const SceneMesh& mesh, std::vector<Vec3>& positions, std::vector<Vec3>& normals) const {
    positions.resize(mesh.vertices.size());
    normals.resize(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const int node = mesh.bones.empty() ? mesh.node : mesh.bones[i];
        const Mat4 w = nodes[std::size_t(node)].object();
        positions[i] = transformPoint(mesh.vertices[i].position, w);
        normals[i] = normalize(transformVector(mesh.vertices[i].normal, w));
    }
}

namespace {
template <class T> T curve(const std::array<float, 4>& times, const std::array<T, 4>& values, float t) {
    if (t <= times[0]) return values[0];
    for (std::size_t k = 1; k < 4; ++k)
        if (t <= times[k]) return lerp(values[k - 1], values[k], (t - times[k - 1]) / std::max(times[k] - times[k - 1], 1e-6f));
    return values[3];
}
}  // namespace
Vec3 SceneEmitter::sizeAt(float t) const { return sizeCurve ? curve(sizeTime, sizes, t) : sizes[0]; }
float SceneEmitter::alphaAt(float t) const { return alphaCurve ? curve(alphaTime, alpha, t) : alpha[0]; }
const SceneEmitter* Scene::findEmitter(std::string_view name) const {
    for (const SceneEmitter& e : emitters)
        if (e.name == name) return &e;
    return nullptr;
}

std::array<float, 2> Flipbook::offset(float seconds) const {
    const int frame = int(std::fmod(std::max(seconds, 0.0f) / frameTime, float(frames))) % frames;
    const int columns = std::max(int(1 / stepU + 0.5f), 1);
    return {float(frame % columns) * stepU, float(frame / columns) * stepV};
}

bool Scene::isBelow(int node, int ancestor) const {
    while (node >= 0 && node != ancestor) node = nodes[std::size_t(node)].parent;
    return node >= 0;
}

std::vector<Scene> parseScenes(const Chunk& root) {
    std::vector<Scene> out;
    for (const Chunk& c : root.children)
        if (c.list && c.tag == fourcc("SCEN")) {
            Scene s;
            Builder(root, s).build(c);
            out.push_back(std::move(s));
        }
    return out;
}
}  // namespace et::original
