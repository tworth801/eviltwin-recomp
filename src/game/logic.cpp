#include "game/logic.h"

#include "game/iris.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace et {
using original::fourcc;
using original::LogicObject;
using original::LogicRule;
namespace {
using Type = LogicObject::Type;
constexpr std::uint32_t kClip = fourcc("CAN\xC9"), kMeshState = fourcc("CMS\xC8"), kNodeState = fourcc("CNO\xC4");
constexpr std::uint32_t kZone = fourcc("CTR\xC7"), kCameraState = fourcc("CCA\xCD");
// The black between levels closes and opens. Orig: Objects/Cyprien.Sco, Interface.FadeIn and Interface.FadeOut
constexpr std::uint32_t kFadeOut = 0x8EC398;
bool opens(const original::LogicObject& o) { return o.uid == kFadeOut; }
float fadeTime(const original::LogicObject& o) { return opens(o) ? Iris::kOpening : Iris::kClosing; }
constexpr float kArriving = 0.3f;  // own value: seconds
constexpr float kHeroOffLimit = 20;    // own safeguard: rules that never give him back
constexpr int kChargePoints = 3;       // own value: life the charge of SuperCyp takes
constexpr std::uint32_t kSound2d = fourcc("CS2\xC4"), kSound3d = fourcc("CS3\xC4"), kMultiSound = fourcc("CMS\xC4");
constexpr std::uint32_t kGenerator = fourcc("CGE\xCE");
constexpr std::uint32_t kBlend = fourcc("CBG\xD0");
constexpr float kPhaseSpeed = 0.1024f, kSinkSpeed = 0.06f;

std::uint32_t bits(float f) { return std::bit_cast<std::uint32_t>(f); }

// Properties 18..49 of the hero count the objects of the story, 50.. the rest.
// Orig: EvilTwin.exe 0x004A26F0 (properties), 0x004AD420 (counts)
int itemOfProperty(int p) {
    if (p == 17) return Item::Save;
    if (p >= 18 && p <= 49) return p - 6;
    if (p == 50) return Item::Life;
    if (p == 51) return Item::Bear;
    if (p >= 53 && p <= 56) return p - 52;
    if (p >= 57 && p <= 61) return Item::UpgradeFirst + p - 57;
    return -1;
}
// Hero actions 51..66 give and take objects of the story; negative: taken.
int itemOfAction(int a) {
    if (a >= 51 && a <= 54) return a - 15;
    constexpr int taken[] = {13, 19, 21, 23, 25, 26, 27, 28, 29, 31, 32, 39};
    return a >= 55 && a <= 66 ? -taken[a - 55] : 0;
}
// Where in "asnd" it says whether the sound starts by itself; the times to fade come before it.
std::size_t autoStart(const LogicObject& o) { return 3 + std::min(o.u32(fourcc("asnd"), 0), 2u); }
bool shotMatches(int event, ShotKind k) {
    switch (event) {
        case 1: case 5: return k == ShotKind::Vince;
        case 2: return k == ShotKind::Plain;
        case 3: return k == ShotKind::Fireball;
        case 6: return k == ShotKind::Joce;
        case 12: return k == ShotKind::Dave;
        case 13: return k == ShotKind::Steph;
        default: return false;
    }
}
bool isShot(int event) {
    for (int k = 0; k <= int(ShotKind::Fireball); ++k)
        if (shotMatches(event, ShotKind(k))) return true;
    return false;
}
}  // namespace

std::optional<std::uint32_t> Persistent::get(std::uint32_t uid, int property) const {
    const auto i = values_.find({uid, property});
    return i == values_.end() ? std::nullopt : std::optional(i->second);
}
void Persistent::newMission(const original::Scenario& s) {
    std::erase_if(values_, [&](const auto& v) {
        const auto* k = s.variable(v.first.first, v.first.second);
        return k && k->perMission;
    });
}
std::string Persistent::text() const {
    std::string s;
    for (const auto& [k, v] : values_)
        s += (s.empty() ? "" : " ") + std::to_string(k.first) + ":" + std::to_string(k.second) + ":" + std::to_string(v);
    return s;
}
Persistent Persistent::parse(std::string_view text) {
    Persistent p;
    const std::string s(text);
    for (const char* c = s.c_str(); *c;) {
        char* end = nullptr;
        unsigned long v[3] = {};
        for (int i = 0; i < 3; ++i) {
            v[i] = std::strtoul(c, &end, 10);
            if (end == c || (i < 2 && *end != ':')) return p;
            c = i < 2 ? end + 1 : end;
        }
        if (v[1] < 1000) p.set(std::uint32_t(v[0]), int(v[1]), std::uint32_t(v[2]));
        while (*c == ' ') ++c;
    }
    return p;
}

Logic::Logic(original::LogicData data, std::vector<original::AnimationSet>& sets, original::Scene& scene, const HeroModel& hero) : data_(std::move(data)) {
    for (const original::Face& f : data_.faces)
        if (FacePlayer p(f, scene); p.works()) faces_.push_back(std::move(p));
    // Clips by id, with the set they belong to.
    struct Place { std::size_t set; const original::Clip* clip; };
    std::map<std::uint32_t, Place> places;
    for (std::size_t s = 0; s < sets.size(); ++s) {
        for (const original::Clip& c : sets[s].clips) places.emplace(c.id, Place{s, &c});
        for (const original::Clip& c : sets[s].groups) places.emplace(c.id, Place{s, &c});
    }
    std::map<std::uint32_t, int> known;
    std::map<std::size_t, int> tracks;
    std::vector<std::size_t> taken;
    const auto clip = [&](const auto& self, std::uint32_t id) -> int {
        if (const auto k = known.find(id); k != known.end()) return k->second;
        const auto p = places.find(id);
        if (p == places.end()) return -1;
        const int at = int(clips_.size());
        known[id] = at;
        clips_.push_back({-1, *p->second.clip, {}});
        if (p->second.clip->animation < 0) {
            for (const std::uint32_t part : p->second.clip->parts)
                if (const int q = self(self, part); q >= 0) clips_[std::size_t(at)].parts.push_back(q);
        } else {
            const auto [t, fresh] = tracks.emplace(p->second.set, int(taken.size()));
            if (fresh) taken.push_back(p->second.set);
            clips_[std::size_t(at)].track = t->second;
        }
        return at;
    };

    const std::size_t n = data_.objects.size();
    characterOf_.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i)
        if (data_.objects[i].type == Type::Character)
            if (auto c = Character::create(data_, int(i), sets, scene)) {
                characterOf_[i] = int(characters.size());
                characters.push_back(std::move(*c));
            }
    for (Character& c : characters)
        for (const Character& other : characters)
            if (data_.objects[std::size_t(c.object())].name.substr(0, 6) == data_.objects[std::size_t(other.object())].name.substr(0, 6)) c.borrowHand(other, scene);
    seen_.resize(characters.size());
    particles = Particles(scene);
    bolts = Bolts(scene);
    trailsOn.assign(scene.trails.size(), 1);
    bossOf_.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i)
        if (auto b = Boss::create(data_, int(i), sets, scene, particles, bolts)) {
            bossOf_[i] = int(bosses.size());
            bosses.push_back(std::move(b));
        }
    bossSeen_.resize(bosses.size());
    state_.resize(n);
    watchers_.resize(n);
    driven_.resize(scene.nodes.size());
    for (std::size_t i = 0; i < n; ++i) {
        const LogicObject& o = data_.objects[i];
        State& s = state_[i];
        if (o.type == Type::Hero) heroes_.push_back(int(i));
        for (const auto& r : o.references) {
            if (r.tag == kMeshState || r.tag == kNodeState || (r.tag == kCameraState && o.type == Type::Camera)) {
                const int node = scene.findAttached(r.id);
                if (s.node < 0) s.node = node;
                if (r.tag == kNodeState) s.nodes.push_back(node);
            } else if (r.tag == kSound2d || r.tag == kSound3d || r.tag == kMultiSound) {
                s.sounds.push_back(r.id);
            } else if (r.tag == fourcc("COM\xCE") || r.tag == fourcc("CSP\xD4") || r.tag == fourcc("CAM\xC2")) {
                s.node = scene.findAttached(r.id);
                for (std::size_t l = 0; s.node >= 0 && l < scene.lamps.size(); ++l)
                    if (scene.lamps[l].node == s.node) {
                        s.lamp = int(l);
                        std::copy_n(scene.lamps[l].color, 3, s.lampColor);
                    }
            } else if (r.tag == kGenerator) {
                if (const int g = particles.find(r.id); g >= 0) s.generators.push_back(g);
            } else if (r.tag == fourcc("CFX\xCC")) {
                s.bolt = bolts.find(r.id);
            } else if (r.tag == fourcc("CTR\xCC")) {
                for (std::size_t t = 0; t < scene.trails.size(); ++t)
                    if (scene.trails[t].id == r.id) s.trail = int(t);
            } else if (r.tag == kZone) {
                for (std::size_t z = 0; z < scene.zones.size(); ++z)
                    if (scene.zones[z].id == r.id) s.zone = int(z);
            }
        }
        std::size_t k = 0;
        const auto next = [&] {
            while (k < o.references.size() && o.references[k].tag != kClip) ++k;
            return k < o.references.size() ? clip(clip, o.references[k++].id) : -1;
        };
        if (o.type == Type::Helm || o.type == Type::Propellers) {
            const bool helm = o.type == Type::Helm;
            const auto number = [&](std::size_t w) { return o.f32(helm ? fourcc("amg2") : fourcc("amg3"), w); };
            games_.push_back({int(i), Contest({number(0), number(1), number(2), number(3), helm ? 0 : number(4)})});
            for (const auto& set : sets)
                for (const auto& b : set.blends)
                    if (b.id == o.reference(kBlend))
                        for (std::size_t b2 = 0; b2 < 2; ++b2) games_.back().blend[b2] = clip(clip, b.clips[b2]);
            for (int c = 0; c < (helm ? 5 : 6); ++c) s.clips.push_back(next());
        } else if (o.type == Type::WineCellar) {
            Cellar c;
            c.object = int(i);
            c.needed = int(o.u32(fourcc("amg1"), 7));
            c.radius = o.f32(fourcc("amg1"), 8);
            c.low = o.f32(fourcc("amg1"), 9);
            c.high = o.f32(fourcc("amg1"), 10);
            c.rise = o.f32(fourcc("amg1"), 11);
            for (int q = 0; q < 3; ++q) s.clips.push_back(next());
            if (s.nodes.size() > 2) {
                c.wine = s.nodes[0];
                for (std::size_t q = 0; q < 2; ++q) {
                    c.grapes[q].clip = s.clips[q];
                    // Its first child moves along the belt.
                    for (std::size_t k = 0; k < scene.nodes.size() && c.grapes[q].node < 0; ++k)
                        if (s.nodes[q + 1] >= 0 && scene.nodes[k].parent == s.nodes[q + 1]) c.grapes[q].node = int(k);
                }
            }
            for (const auto& r : o.references)
                if (r.tag == kMeshState)
                    if (const int node = scene.findAttached(r.id); node >= 0) c.crushers.push_back(node);
            if (c.wine >= 0 && c.grapes[0].node >= 0 && c.grapes[1].node >= 0 && c.grapes[0].clip >= 0 && c.grapes[1].clip >= 0 && s.clips[2] >= 0) {
                driven_[std::size_t(c.wine)] = true;
                cellars_.push_back(std::move(c));
            }
        } else if (o.type == Type::Animation) {
            s.clips.assign(1, next());
        } else if (o.type == Type::BiState) {
            s.clips.assign(4, -1);
            const std::uint32_t mask = o.u32(fourcc("abis"), 4);
            for (std::size_t b = 0; b < 4; ++b)
                if (mask & 1u << b) s.clips[b] = next();
        } else if (o.type == Type::NState) {
            // Per state: the way down (1), at rest (2), the way up (4).
            // Orig: EvilTwin.exe 0x0048F850
            const auto d = o.data.find(fourcc("anst"));
            const std::size_t states = std::min<std::size_t>(o.u32(fourcc("anst"), 0), 64);
            s.clips.assign(states * 3, -1);
            for (std::size_t q = 0; q < states && d != o.data.end() && 12 + q < d->second.size(); ++q)
                for (std::size_t b = 0; b < 3; ++b)
                    if (d->second[12 + q] & 1u << b) s.clips[q * 3 + b] = next();
        }
        switch (o.type) {
            case Type::BiState: case Type::Platform: case Type::Net: case Type::Mesh: case Type::NState: case Type::Conveyor: case Type::Seesaw:
                if (s.node >= 0) driven_[std::size_t(s.node)] = true;
                break;
            default: break;
        }
        if (o.type == Type::Rope && s.bolt >= 0) {
            s.clips.assign(1, next());
            bolts.off(s.bolt);
        }
        if ((o.type == Type::Platform || o.type == Type::Seesaw) && s.node >= 0)
            platforms_.push_back({int(i), scene.nodes[std::size_t(s.node)].local, {}, {}});
    }
    for (const auto& b : bosses) {
        state_[std::size_t(b->object())].node = b->root();
        for (const int k : b->moves()) driven_[std::size_t(k)] = true;
    }
    // The clips of the films. Those that nothing else uses repeat an idle clip until then.
    const std::size_t used = taken.size();
    for (const original::Film& f : data_.films)
        for (const original::Film::Tool& t : f.tools)
            if (t.kind == original::Film::Kind::Clip)
                if (const auto id = data_.ids.find(t.target.uid); id != data_.ids.end())
                    if (const int c = clip(clip, id->second); c >= 0) filmClips_[t.target.uid] = c;
    std::vector<int> idles(taken.size(), -1);
    for (std::size_t k = used; k < taken.size(); ++k) {
        const original::AnimationSet& set = sets[taken[k]];
        bool person = false;
        for (std::size_t n = 0; n < scene.nodes.size() && !person; ++n)
            person = scene.nodes[n].id && std::find(set.targets.begin(), set.targets.end(), scene.nodes[n].id) != set.targets.end() && isCharacter(scene, int(n));
        if (const int c = person ? -1 : set.idle(); c >= 0) {
            idles[k] = clip(clip, set.clips[std::size_t(c)].id);
            if (idles[k] >= 0) clips_[std::size_t(idles[k])].clip.segments[0].loop = true;
        }
    }
    for (const original::Film& f : data_.films)
        for (const original::Film::Tool& t : f.tools)
            if (t.kind == original::Film::Kind::Movement && f.players[std::size_t(t.player)].object.uid)
                if (const int n = nodeOf(scene, f.players[std::size_t(t.player)].object); n >= 0 && !isCharacter(scene, n)) driven_[std::size_t(n)] = true;
    // Hands over the sets; pointers into `sets` are not used from here on.
    for (const std::size_t s : taken) {
        original::AnimationBinding binding(sets[s], scene);
        for (const std::uint32_t target : sets[s].targets)
            for (std::size_t k = 0; target && k < scene.nodes.size(); ++k)
                if (scene.nodes[k].id == target) driven_[k] = true;
        tracks_.push_back({std::move(sets[s]), std::move(binding)});
        tracks_.back().idle = idles[tracks_.size() - 1];
    }
    std::sort(taken.rbegin(), taken.rend());
    for (const std::size_t s : taken) sets.erase(sets.begin() + std::ptrdiff_t(s));
    // Cyprien's own clips lie in his file.
    if (hero.scene && hero.sets && hero.ids) {
        heroIds_ = *hero.ids;
        if (hero.faces) heroFaces_ = *hero.faces;
        std::map<std::size_t, int> own;
        for (const original::Film& f : data_.films)
            for (const original::Film::Tool& t : f.tools) {
                const auto id = t.kind != original::Film::Kind::Clip || filmClips_.contains(t.target.uid) ? hero.ids->end() : hero.ids->find(t.target.uid);
                if (id == hero.ids->end()) continue;
                for (std::size_t q = 0; q < hero.sets->size(); ++q)
                    for (const original::Clip& c : (*hero.sets)[q].clips) {
                        if (c.id != id->second || filmClips_.contains(t.target.uid)) continue;
                        const auto [track, fresh] = own.emplace(q, int(tracks_.size()));
                        if (fresh) {
                            tracks_.push_back({(*hero.sets)[q], original::AnimationBinding((*hero.sets)[q], *hero.scene)});
                            tracks_.back().hero = true;
                        }
                        filmClips_[t.target.uid] = int(clips_.size());
                        clips_.push_back({track->second, c, {}});
                    }
            }
    }

    std::map<std::array<int, 3>, int> detectors;
    for (std::size_t r = 0; r < data_.rules.size(); ++r) {
        for (const LogicRule::Property& p : data_.rules[r].properties) {
            if (data_.objects[std::size_t(p.object)].type == Type::Cinematic && p.index == 4)
                state_[std::size_t(p.object)].nodes.push_back(int(p.value));
            auto& w = watchers_[std::size_t(p.object)];
            if (w.empty() || w.back() != int(r)) w.push_back(int(r));
        }
        std::vector<int> own;
        for (const LogicRule::Detection& d : data_.rules[r].detections) {
            const auto [k, fresh] = detectors.emplace(std::array{d.detector, d.event, d.target}, int(detectors_.size()));
            if (fresh) detectors_.push_back({d.detector, d.event, d.target, false, false, {}});
            detectors_[std::size_t(k->second)].rules.push_back(int(r));
            own.push_back(k->second);
        }
        ruleDetectors_.push_back(std::move(own));
        // Films wait for the same button, to go on; that is no reason to call him.
        if (!data_.rules[r].detections.empty() && std::any_of(data_.rules[r].properties.begin(), data_.rules[r].properties.end(), [&](const LogicRule::Property& p) {
                return data_.objects[std::size_t(p.object)].type == Type::Control && (p.index == 10 || p.index == 11) && (p.op == 1 || p.op == 14) && p.value == 1;
            }))
            useRules_.push_back(int(r));
        for (const LogicRule::Detection& d : data_.rules[r].detections)
            for (const LogicRule::Action& a : data_.rules[r].actions)
                if (bossOf_[std::size_t(a.object)] >= 0 && data_.objects[std::size_t(d.detector)].type == Type::Hero && d.phase == LogicRule::Started && isShot(d.event))
                    cues_.push_back({int(r), d.target, a.object, a.index});
    }
    for (std::size_t i = 0; i < n; ++i)
        if (data_.objects[i].type == Type::Cinematic) {
            auto& v = state_[i].nodes;
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end()), v.end());
        }
    queued_.resize(data_.rules.size());
    visible.resize(scene.nodes.size());
    solid.assign(scene.nodes.size(), true);
    shootable.assign(scene.nodes.size(), false);
    unseen.assign(scene.nodes.size(), false);
    opacity.assign(scene.nodes.size(), 1.0f);
    for (std::size_t i = 0; i < scene.nodes.size(); ++i) visible[i] = scene.nodes[i].visible;
    for (const original::SceneCollider& c : scene.colliders)
        if (!c.solid && (c.moving || c.owner >= 0)) solid[std::size_t(c.owner >= 0 ? c.owner : c.node)] = false;
    solidAtStart_ = solid;
}

// Orig: EvilTwin.exe 0x004036F0 (everything on), 0x004CB840 (reset)
void Logic::start(original::Scene& scene, const original::Scenario* scenario, const Persistent* saved) {
    arriving_ = kArriving;
    particles.startAmbient();
    bolts.startAmbient();
    for (auto& b : bosses) {
        Boss::World w = world(scene);
        b->reset(w);
        b->activate(w);
    }
    for (std::size_t i = 0; i < state_.size(); ++i) {
        const LogicObject& o = data_.objects[i];
        State& s = state_[i];
        s.active = true;
        if (characterOf_[i] >= 0) characters[std::size_t(characterOf_[i])].activate();
        if (o.type == Type::Cinematic) s.value = -1;
        switch (o.type) {
            case Type::Bool: s.value = 0; break;
            case Type::Lamp: switchLamp(scene, int(i), true); break;
            case Type::Generator: s.goal = int(o.u32(fourcc("age3"), 0)); updateGenerator(int(i), 0); break;
            case Type::Int: s.value = o.u32(fourcc("aint"), 1) ? int(o.u32(fourcc("aint"), 0)) : 0; break;
            // The fades of the interface begin off; scenes of the story have a copy as it was when it was saved.
            case Type::BiState: setBiState(int(i), !o.external && !o.name.starts_with("Interface.Fade") && o.u32(fourcc("abis"), 1) != 0); s.wanted |= o.external && opens(o); break;
            case Type::NState: setNState(int(i), int(o.u32(fourcc("anst"), 1))); break;
            case Type::Game: s.value = 1; break;
            case Type::Sound: if (o.u32(fourcc("asnd"), autoStart(o))) soundAct(int(i), 2, 0); break;
            case Type::Bonus: s.value = s.node < 0 || visible[std::size_t(s.node)]; break;
            case Type::CheckPoint:
                for (std::size_t k = 0; k < s.nodes.size(); ++k)
                    if (o.u32(fourcc("ack2"), 1 + 3 * k)) s.value = int(k);
                break;
            default: break;
        }
        if (o.type == Type::Bonus)
            for (const original::SceneBonus& b : scene.bonuses)
                if (b.uid == o.uid) s.value = visible[std::size_t(b.node)];
        if (!scenario) continue;
        for (auto v = std::lower_bound(scenario->variables.begin(), scenario->variables.end(), o.uid,
                                       [](const auto& a, std::uint32_t u) { return a.uid < u; });
             v != scenario->variables.end() && v->uid == o.uid; ++v) {
            const auto kept = saved ? saved->get(o.uid, v->property) : std::nullopt;
            if (kept) setProperty(scene, int(i), v->property, *kept);
            else setProperty(scene, int(i), v->property, v->initial);
        }
    }
    for (const Track& t : tracks_) play(t.idle);
    for (Game& g : games_) mix(g.blend, 0);
    for (Cellar& c : cellars_) {
        play(state_[std::size_t(c.object)].clips[2]);
        for (const auto& g : c.grapes) hold(g.clip, false);
        c.level = c.low + (c.won ? c.high - c.low : 0);
    }
    for (std::size_t i = 0; i < state_.size(); ++i)
        if (bossOf_[i] < 0) changed(int(i));
    noticeCharacters();
    noticeBosses();
    pose(scene, 1);
    scene.updateWorld();
}
bool Logic::switched(int object) const {
    return std::any_of(data_.rules.begin(), data_.rules.end(), [&](const auto& r) {
        return std::any_of(r.actions.begin(), r.actions.end(), [&](const auto& a) { return a.object == object && a.index == 2; });
    });
}
// Orig: EvilTwin.exe 0x004036F0 family, slot 0x40 of the objects
void Logic::restart(original::Scene& scene) {
    heroActive_ = true;
    heroOff_ = 0;
    camera_ = filmCamera_ = -1;
    if ((!shows_.empty() || !rests_.empty()) && hush) hush(0);
    rests_.clear();
    for (const auto& f : std::exchange(shows_, {})) abandon(*f);
    sign_.clear();
    force_ = {};
    planeWind_ = {};
    ball_ = -1;
    conveyor_ = -1;
    arriving_ = kArriving;
    for (Detector& d : detectors_) d.now = d.before = false;
    for (Character& c : characters) c.returnHome();
    for (auto& b : bosses) {
        Boss::World w = world(scene);
        b->heroRestarted(w);
        if (w.placeHero) events.teleport = w.placeHero;
    }
    for (std::size_t i = 0; i < state_.size(); ++i) {
        const LogicObject& o = data_.objects[i];
        State& s = state_[i];
        if (o.type == Type::BiState && o.u32(fourcc("abi1"), 0)) setBiState(int(i), o.u32(fourcc("abis"), 1) != 0);
        else if (o.type == Type::BiState && o.external) { setBiState(int(i), false); s.wanted = opens(o); }
        else if (o.type == Type::Timer || o.type == Type::Camera) { s.value = 0; s.time = 0; }
        else continue;
        changed(int(i));
    }
    for (const int h : heroes_) changed(h);
    noticeBosses();
    pose(scene, 1);
    scene.updateWorld();
}
void Logic::store(const original::Scenario& scenario, Persistent& out) const {
    for (std::size_t i = 0; i < state_.size(); ++i)
        for (const original::Scenario::Variable& v : scenario.variables)
            if (v.uid == data_.objects[i].uid) out.set(v.uid, v.property, property(int(i), v.property));
}

// ---- Animations. Orig: EvilTwin.exe 0x00425F40 ----
void Logic::play(int index, int segment) {
    if (index < 0) return;
    ClipRef& c = clips_[std::size_t(index)];
    c.ended = false;
    if (segment >= 0 && segment < int(c.clip.segments.size())) c.segment = segment;
    for (const int p : c.parts) play(p);
    if (c.track < 0) return;
    Track& t = tracks_[std::size_t(c.track)];
    const original::Clip::Segment& g = c.clip.segments[std::size_t(c.segment)];
    if (g.reset || t.clip != index) t.frame = c.clip.backwards ? g.start + g.length : g.start;
    t.previous = t.frame;
    t.clip = index;
    t.segment = c.segment;
    t.swept[0] = t.swept[1] = t.frame;
    t.playing = t.posed = true;
    t.moved = 2;
}
void Logic::stop(int index) {
    if (index < 0) return;
    const ClipRef& c = clips_[std::size_t(index)];
    for (const int p : c.parts) stop(p);
    if (c.track >= 0 && tracks_[std::size_t(c.track)].clip == index) tracks_[std::size_t(c.track)].playing = false;
}
void Logic::hold(int index, bool atEnd) {
    if (index < 0) return;
    ClipRef& c = clips_[std::size_t(index)];
    c.segment = 0;
    for (const int p : c.parts) hold(p, atEnd);
    if (c.track < 0) return;
    Track& t = tracks_[std::size_t(c.track)];
    const original::Clip::Segment& g = c.clip.segments[0];
    t.clip = index;
    t.segment = 0;
    t.frame = t.previous = atEnd != c.clip.backwards ? g.start + g.length : g.start;
    t.playing = false;
    t.posed = true;
    t.moved = 2;
}
bool Logic::playing(int index) const {
    if (index < 0) return false;
    const ClipRef& c = clips_[std::size_t(index)];
    if (c.track >= 0) return tracks_[std::size_t(c.track)].clip == index && tracks_[std::size_t(c.track)].playing;
    return std::any_of(c.parts.begin(), c.parts.end(), [&](int p) { return playing(p); });
}
bool Logic::ended(int index) const {
    if (index < 0) return false;
    const ClipRef& c = clips_[std::size_t(index)];
    if (c.track >= 0) return c.ended;
    return !playing(index) && std::any_of(c.parts.begin(), c.parts.end(), [&](int p) { return ended(p); });
}
void Logic::advance(float dt) {
    for (ClipRef& c : clips_) c.ended = false;
    for (Track& t : tracks_) {
        t.previous = t.frame;
        if (t.playing && t.mixed >= 0) {
            const original::Clip& m = clips_[std::size_t(t.mixed)].clip;
            t.mixedFrame = m.length > 0 ? m.start + std::fmod(std::max(t.mixedFrame - m.start, 0.0f) + m.fps * dt, m.length) : m.start;
        }
        t.moved = std::max(0, t.moved - 1);
        t.swept[0] = t.swept[1] = t.frame;
        t.wrapped = false;
        if (!t.playing) continue;
        t.moved = 2;
        ClipRef& c = clips_[std::size_t(t.clip)];
        const original::Clip::Segment& g = c.clip.segments[std::size_t(t.segment)];
        t.frame += (c.clip.backwards ? -1.0f : 1.0f) * g.fps * dt;
        t.swept[1] = t.frame;
        const float past = c.clip.backwards ? g.start - t.frame : t.frame - (g.start + g.length);
        if (past < 0 && g.length > 0) continue;
        if (g.loop && g.length > 0) {
            const float over = std::fmod(std::max(past, 0.0f), g.length);
            t.frame = t.previous = t.swept[1] = c.clip.backwards ? g.start + g.length - over : g.start + over;
            t.wrapped = true;
            continue;
        }
        t.frame = c.clip.backwards ? g.start : g.start + g.length;
        const bool last = c.clip.segments.size() == 1;
        const int count = int(c.clip.segments.size());
        if (!last) c.segment = t.segment = !c.clip.backwards ? (t.segment + 1) % count : t.segment > 1 ? t.segment - 1 : count - 1;
        if (last || g.stop) {
            t.playing = false;
            c.ended = true;
        } else {
            const original::Clip::Segment& q = c.clip.segments[std::size_t(t.segment)];
            t.frame = t.previous = c.clip.backwards ? q.start + q.length : q.start;
        }
    }
}
void Logic::pose(original::Scene& scene, float alpha) const {
    original::Pose p;
    for (const Track& t : tracks_) {
        if (!t.posed || t.moved == 0 || t.hero) continue;
        t.set.sample(clips_[std::size_t(t.clip)].clip.animation, lerp(t.previous, t.frame, alpha), p);
        if (t.mixed >= 0 && t.weight > 0) {
            original::Pose other;
            t.set.sample(clips_[std::size_t(t.mixed)].clip.animation, t.mixedFrame, other);
            original::blend(p, other, t.weight);
        }
        t.binding.apply(p, scene);
    }
    for (const Platform& f : platforms_) {
        const Vec3 at = lerp(f.offset[0], f.offset[1], alpha), turn = lerp(f.turn[0], f.turn[1], alpha);
        original::SceneNode& n = scene.nodes[std::size_t(state_[std::size_t(f.object)].node)];
        const float angle = length(turn);
        const Vec3 axis = angle > 1e-6f ? turn * (std::sin(angle / 2) / angle) : Vec3{};
        n.local = rotationMatrix(original::Quat{axis.x, axis.y, axis.z, std::cos(angle / 2)}) * f.rest * Mat4::scaleTranslate({1, 1, 1}, at);
        n.animated = true;
    }
    for (const Cellar& c : cellars_) {  // over what its clip does with it
        original::SceneNode& n = scene.nodes[std::size_t(c.wine)];
        n.local.m[3][2] = c.level;
        n.animated = true;
    }
    for (const Character& c : characters)
        if (!filmed(c.root())) c.pose(scene, alpha);
    for (const auto& b : bosses)
        if (!filmed(b->root())) b->pose(scene, alpha);
    poseFilms(scene);
}
bool Logic::isCharacter(const original::Scene& scene, int node) const {
    return std::any_of(characters.begin(), characters.end(), [&](const Character& c) { return scene.isBelow(node, c.root()); }) ||
           isBoss(scene, node);
}
bool Logic::isBoss(const original::Scene& scene, int node) const {
    return std::any_of(bosses.begin(), bosses.end(), [&](const auto& b) { return b->owns(scene, node); });
}
Boss::World Logic::world(original::Scene& scene) {
    Boss::World w{scene, now_ ? now_->world : nullptr, particles, bolts, now_ ? now_->feet : heroAt_.value_or(Vec3{}), hero_.alive, {}, {}, {}, {}, {}, 0, {}, -1, {}, dt_};
    w.life = [this](std::uint32_t id) {
        for (const Character& c : characters)
            if (data_.objects[std::size_t(c.object())].id == id) return c.life();
        return 0;
    };
    w.show = [this, &scene](int node, bool on) {
        subtree(scene, node, [&](std::size_t n) { visible[n] = on; solid[n] = on; });
    };
    w.solid = [this, &scene](int node, bool on) {
        subtree(scene, node, [&](std::size_t n) { solid[n] = on && solidAtStart_[n]; });
    };
    w.restore = [this, &scene](int node) {
        subtree(scene, node, [&](std::size_t n) { visible[n] = scene.nodes[n].visible; solid[n] = solidAtStart_[n]; });
    };
    w.fade = [this, &scene](int node, float a) { subtree(scene, node, [&](std::size_t n) { opacity[n] = a; }); };
    if (now_) {
        w.standingOn = now_->standingOn;
        for (const LogicInput::Hit& h : now_->hits)
            if (h.node >= 0) w.struck.push_back(h.node);
    }
    return w;
}
void Logic::noticeBosses() {
    for (std::size_t i = 0; i < bosses.size(); ++i) {
        std::vector<std::uint32_t> now;
        for (int p = 0; p < 20; ++p) now.push_back(bosses[i]->property(p));
        std::uint32_t which = 0;
        if (bosses[i]->takeReset()) which = bosses[i]->active() ? bosses[i]->announces() : 0;
        else
            for (std::size_t p = 0; p < now.size(); ++p)
                if (p >= bossSeen_[i].size() || now[p] != bossSeen_[i][p]) which |= 1u << p;
        bossSeen_[i] = std::move(now);
        // Only the rules that ask for just that; a rule that holds would otherwise fire again.
        const int object = bosses[i]->object();
        for (const int r : which ? watchers_[std::size_t(object)] : std::vector<int>{})
            for (const LogicRule::Property& p : data_.rules[std::size_t(r)].properties)
                if (p.object == object && p.index >= 0 && p.index < 32 && which >> p.index & 1) { queue(r); break; }
    }
}
void Logic::noticeCharacters() {
    for (std::size_t i = 0; i < characters.size(); ++i) {
        const Character& c = characters[i];
        const Seen now{c.active(), c.joceDone(), c.life(), int(c.state()), c.milestone()};
        if (now == seen_[i]) continue;
        seen_[i] = now;
        changed(c.object());
    }
}
// Orig: EvilTwin.exe 0x004B1A50
void Logic::movePlatform(Platform& p, float dt) {
    p.offset[0] = p.offset[1];
    p.turn[0] = p.turn[1];
    State& s = state_[std::size_t(p.object)];
    const LogicObject& o = data_.objects[std::size_t(p.object)];
    if (!s.active) return;
    constexpr std::uint32_t kData = fourcc("apla");
    const auto wrap = [](float a) { return std::fmod(a, 2 * kPi); };
    Vec3 offset;
    for (int a = 0; a < 3; ++a) {
        if (!o.u32(kData, std::size_t(1 + a))) continue;
        s.phase[a] = wrap(s.phase[a] + dt * o.f32(kData, std::size_t(8 + a)) * kPhaseSpeed);
        offset[a] = std::sin(s.phase[a]) * o.f32(kData, std::size_t(5 + a));
    }
    if (o.u32(kData, 4)) {
        s.turn = wrap(s.turn + dt * o.f32(fourcc("apl2"), 0) * kPhaseSpeed);
        s.axisPhase = wrap(s.axisPhase + dt * o.f32(kData, 0) * kPhaseSpeed);
        const float lo = o.f32(kData, 11), angle = lo + (o.f32(kData, 12) - lo) * std::sin(s.turn);
        const float c = std::cos(s.axisPhase), d = std::sin(s.axisPhase);
        Vec3 axis;
        switch (o.u32(kData, 13)) {
            case 0: axis = {1, 0, 0}; break;
            case 1: axis = {0, 1, 0}; break;
            case 2: axis = {0, 0, 1}; break;
            case 4: axis = {c, 0, d}; break;
            case 5: axis = {0, c, d}; break;
            default: axis = {c, d, 0}; break;
        }
        p.turn[1] = axis * angle;
    }
    const float speed = o.f32(kData, 14);
    if (s.sinking == 1) {
        s.sink = std::min(s.sink + speed * kSinkSpeed * dt, kPi / 2);
        s.depth = s.depthFrom + (s.depthTo - s.depthFrom) * std::sin(s.sink);
    } else if (s.sinking == 2) {
        s.sink = std::min(s.sink + std::max(100 - speed, 1.0f) * kSinkSpeed * dt, kPi / 2);
        s.depth = s.depthFrom * std::cos(s.sink);
        if (s.sink >= kPi / 2) { s.sinking = 0; s.depth = 0; }
    }
    offset.z -= s.depth;
    p.offset[1] = offset;
}

// "abas" {damping, growth of the rate, how light, least and most degrees, along x?, along y?, weight of a landing},
// "aba2" first rate, "aba4" seconds of rest. Its numbers are per frame of a thirtieth of a second.
// Orig: EvilTwin.exe 0x00486C50
void Logic::moveSeesaw(const original::Scene& scene, Platform& p, const LogicInput& in, float dt) {
    p.turn[0] = p.turn[1];
    State& s = state_[std::size_t(p.object)];
    const LogicObject& o = data_.objects[std::size_t(p.object)];
    if (!s.active) return;
    constexpr std::uint32_t kData = fourcc("abas");
    const float frames = 30 * dt, alongX = o.f32(kData, 5), alongY = o.f32(kData, 6);
    if (s.busy && in.alive) {
        const auto& m = scene.nodes[std::size_t(s.node)].world.m;
        const Vec3 away = Vec3{m[3][0], m[3][1], m[3][2]} - in.feet;
        float push = (away.y * alongY - away.x * alongX) * o.f32(kData, 2) * 0.005f;
        if (const float landing = o.f32(kData, 7); landing > 0 && s.wait == 0) {
            push *= 2 * landing;  // 2: a thousandth of the gravity of what moves
            if (heroSpeed_ < 0) push *= std::clamp(heroSpeed_ * heroSpeed_ * 0.00075f, 1.0f, 10.0f);
        }
        s.turn = std::clamp(s.turn + push * frames, o.f32(kData, 3), o.f32(kData, 4));
        s.swinging = false;
    } else if (s.swinging) {  // it swings back, less and less but faster and faster
        s.turn = 0;
        if (s.depth * s.depth > 1) {
            s.turn = s.depth * std::cos(s.sink);
            s.phaseRate = std::min(s.phaseRate * std::pow(o.f32(kData, 1), frames), 1.0f);
            s.depth *= std::pow(o.f32(kData, 0), frames);
            s.sink = std::fmod(s.sink + s.phaseRate * frames, 2 * kPi);
        } else {
            s.swinging = false;
        }
    } else if (s.wait < o.f32(fourcc("aba4"), 0)) {
        s.wait += dt;
    } else if (s.turn != 0) {
        s.swinging = true;
        s.depth = s.turn;
        s.phaseRate = o.f32(fourcc("aba2"), 0);
        s.sink = s.wait = 0;
    }
    // The axis is one of the world; the turn comes before the place at rest.
    const int parent = scene.nodes[std::size_t(s.node)].parent;
    const Mat4 rest = parent >= 0 ? p.rest * scene.nodes[std::size_t(parent)].world : p.rest;
    p.turn[1] = normalize(transformVector({alongY, alongX, 0}, affineInverse(rest))) * radians(s.turn);
}

// "aecl" {point, point (cm), rad/s, follows an animation?, hurts?, damage}: a skipping rope between two girls.
// Orig: EvilTwin.exe 0x0047BE80
void Logic::swingRope(int object, const LogicInput& in, float dt) {
    State& s = state_[std::size_t(object)];
    const LogicObject& o = data_.objects[std::size_t(object)];
    if (!s.active || !s.busy || s.bolt < 0) return;
    constexpr std::uint32_t kData = fourcc("aecl");
    int clip = s.clips.empty() ? -1 : s.clips[0];
    while (clip >= 0 && clips_[std::size_t(clip)].track < 0) clip = clips_[std::size_t(clip)].parts.empty() ? -1 : clips_[std::size_t(clip)].parts[0];
    if (o.u32(kData, 7)) {
        if (clip >= 0) {
            const ClipRef& c = clips_[std::size_t(clip)];
            if (c.clip.length > 0) s.turn = (tracks_[std::size_t(c.track)].frame - c.clip.start) / c.clip.length * 2 * kPi;
        }
    } else {
        s.turn = std::fmod(s.turn + o.f32(kData, 6) * dt, 2 * kPi);
    }
    const Bolts::Bolt& b = bolts.all()[std::size_t(s.bolt)];
    const Vec3 middle = (b.from + b.to) * 0.5f, axis = normalize(b.from - b.to);
    const auto turned = [&](std::size_t at) {
        const Vec3 v = Vec3{o.f32(kData, at), o.f32(kData, at + 1), o.f32(kData, at + 2)} - middle;
        return middle + v * std::cos(s.turn) + cross(axis, v) * std::sin(s.turn) + axis * (dot(axis, v) * (1 - std::cos(s.turn)));
    };
    bolts.bend(s.bolt, turned(0), turned(3));
    bool hit = false;
    if (o.u32(kData, 8) && in.alive) {
        constexpr float kRadius = 28, kHeight = 110;  // cm, as his capsule
        for (const Vec3& p : bolts.line(s.bolt)) {
            const Vec3 near{in.feet.x, in.feet.y, std::clamp(p.z, in.feet.z + kRadius, in.feet.z + kHeight - kRadius)};
            hit |= length(p - near) < kRadius;
        }
    }
    const bool before = std::exchange(s.ended, hit);
    if (hit || before) changed(object);
}

// "acsh" {cm, seconds}. Orig: EvilTwin.exe 0x004838F0 (start), 0x00483950 (step)
void Logic::updateShake(int object, float dt) {
    State& s = state_[std::size_t(object)];
    const LogicObject& o = data_.objects[std::size_t(object)];
    if (!s.busy) return;
    s.time += dt;
    s.wait -= dt;
    if (s.time >= o.f32(fourcc("acsh"), 1)) {
        s.busy = false;
        shake_ = 0;
    } else if (s.wait <= 0) {
        s.wait += 1.0f / 30;
        shake_ = random() * o.f32(fourcc("acsh"), 0);
    }
}

// Sinks in, and throws him up: every next time less, until it holds him.
// Orig: EvilTwin.exe 0x004B04D0 (step), 0x004AFD10 (load), 0x004B0D40, 0x004B0F10
void Logic::updateNet(const original::Scene& scene, int object, const LogicInput& in, float dt) {
    State& s = state_[std::size_t(object)];
    const LogicObject& o = data_.objects[std::size_t(object)];
    if (!in.grounded || s.node < 0) return;
    if (in.standingOn < 0 || !scene.isBelow(in.standingOn, s.node)) {
        s.depth = 0;  // stood on something else: starts anew
        return;
    }
    if (!s.busy || s.wanted) return;
    // After one byte in "anet" the numbers no longer stand in line.
    const auto d = o.data.find(fourcc("anet"));
    if (d == o.data.end() || d->second.size() < 29) return;
    float less, force, give;
    std::memcpy(&less, d->second.data() + 17, 4);
    std::memcpy(&force, d->second.data() + 21, 4);
    std::memcpy(&give, d->second.data() + 25, 4);
    const bool byFall = o.u32(fourcc("ane5"), 0) != 0;
    if (s.time <= 0) s.sink = fallen_;
    s.time += dt;
    // A tenth of give / mass per frame, to 1.5; then it comes back up. Assumption: 30 frames a second.
    const float step = 0.1f * give / std::max(o.f32(fourcc("anet"), 0), 0.01f);
    if (step <= 0 || s.time < (std::floor(1.5f / step) + 2) / 30) return;
    s.wanted = true;  // once, until he comes on it again
    s.depth = s.depth > 0 ? s.depth * less : byFall ? force * std::sqrt(s.sink) : force;
    if (s.depth < o.f32(fourcc("ane4"), 0)) { s.depth = 0; return; }
    if (!byFall) s.depth = std::min(s.depth, o.f32(fourcc("ane4"), 1));
    events.bounce = s.depth;
}

// ---- Rules ----
void Logic::queue(int rule) {
    if (queued_[std::size_t(rule)]) return;
    queued_[std::size_t(rule)] = true;
    queue_.push_back(rule);
}
void Logic::changed(int object, int property) {
    // Orig: EvilTwin.exe 0x004B42F0
    for (const int r : watchers_[std::size_t(object)]) {
        const auto& p = data_.rules[std::size_t(r)].properties;
        if (property < 0 || std::any_of(p.begin(), p.end(), [&](const auto& q) { return q.object == object && q.index == property; })) queue(r);
    }
}
bool Logic::holds(const LogicRule& r) const {
    for (const LogicRule::Property& p : r.properties) {
        if (!original::compareProperty(p.op, property(p.object, p.index), p.value)) return false;
    }
    const auto& own = ruleDetectors_[std::size_t(&r - data_.rules.data())];
    for (std::size_t i = 0; i < own.size(); ++i) {
        const Detector& d = detectors_[std::size_t(own[i])];
        bool ok = false;
        switch (r.detections[i].phase) {
            case LogicRule::Touching: ok = d.now; break;
            case LogicRule::NotTouching: ok = !d.now; break;
            case LogicRule::Started: ok = d.now && !d.before; break;
            case LogicRule::Stopped: ok = !d.now && d.before; break;
        }
        if (!ok) return false;
    }
    return true;
}
bool Logic::inZone(const original::Scene& scene, int object, Vec3 feet) const {
    const State& s = state_[std::size_t(object)];
    if (s.zone < 0) return false;
    const original::SceneZone& z = scene.zones[std::size_t(s.zone)];
    const Mat4 inverse = z.node >= 0 ? affineInverse(scene.nodes[std::size_t(z.node)].world) : Mat4::identity();
    for (const float h : {5.0f, 50.0f, 100.0f})
        if (z.contains(transformPoint(feet + Vec3{0, 0, h}, inverse))) return true;
    return false;
}
// One of the two is a character. The events are in docs/ENTITIES.md.
bool Logic::detectCharacter(const original::Scene& scene, const LogicInput& in, const Detector& d) const {
    const int by = characterOf_[std::size_t(d.detector)], to = characterOf_[std::size_t(d.target)];
    const int from = data_.objects[std::size_t(d.detector)].type;
    if (by >= 0) {
        const Character& c = characters[std::size_t(by)];
        if (!c.shown()) return false;
        if (data_.objects[std::size_t(d.target)].type == Type::Hero) 
            return d.event == 1 ? c.striking() : d.event == 2 ? c.shotHit() : d.event == 5 && c.blowing();
        const int node = state_[std::size_t(d.target)].node;
        if (d.event != 0 || node < 0 || !in.world || c.floorMover() < 0 || c.floorMover() >= int(in.world->movers.size())) return false;
        return scene.isBelow(in.world->movers[std::size_t(c.floorMover())].node, node);
    }
    if (to < 0) return false;
    const Character& c = characters[std::size_t(to)];
    if (!c.shown()) return false;
    if (from == Type::Trigger) return inZone(scene, d.detector, c.position());
    if (from != Type::Hero || !in.alive || c.life() <= 0) return false;
    const auto reached = [&](Vec3 at) {  // by the shock wave. Orig: 0x004AA230
        at = at - in.waveAt;
        return in.wave > 0 && dot(at, at) <= in.wave * in.wave;
    };
    if (d.event == 10) return reached(c.position());
    // On him, and one of the beats in which it hurts. Orig: the rules of every level with characters
    if (d.event == 4) return in.rayAt == to;
    if (d.event == 9) return in.rayAt == to && in.rayBeat;
    if (d.event == 0 || d.event == 7 || d.event == 8 || d.event == 11 || d.event == 14) {  // body against body
        const Vec3 away = in.feet - c.position();
        const float reach = c.radius() * 0.7f + 28;
        if (away.x * away.x + away.y * away.y > reach * reach || away.z > c.high() + 5 || away.z + 107 < c.low()) return false;
        if (d.event == 11) return in.charging;
        if (d.event == 14) return in.stomping;
        const bool above = away.z > c.high() * 0.8f;
        if (d.event == 0) return above;
        const bool behind = dot(away, c.direction()) < 0;
        return !above && behind == (d.event == 8);
    }
    return std::any_of(in.hits.begin(), in.hits.end(), [&](const LogicInput::Hit& h) { return h.character == to && shotMatches(d.event, h.kind); });
}
void Logic::rollBall(Vec3 way) {
    if (ball_ >= 0) characters[std::size_t(ball_)].drive(way);
}
void Logic::leaveBall() {
    if (ball_ < 0) return;
    characters[std::size_t(ball_)].releaseByJoce();
    endBall();
}
void Logic::endBall() {
    ball_ = -1;
    for (const int hero : heroes_) changed(hero);
}
// A head of the level that follows him: 5 takes him as target, 0 begins, 1 and 6 end.
void Logic::watch(original::Scene& scene, int object, int action) {
    int node = -1;
    for (const auto& r : data_.objects[std::size_t(object)].references) {
        const auto part = data_.parts.find({r.tag, r.id});
        if (r.tag != fourcc("CLA\xD4") || part == data_.parts.end()) continue;
        for (const auto& n : part->second.references)
            if (n.tag == fourcc("CNO\xC4"))
                for (std::size_t i = 0; i < scene.nodes.size(); ++i)
                    if (scene.nodes[i].id == n.id) node = int(i);
    }
    if (node < 0) return;
    auto g = std::find_if(gazes_.begin(), gazes_.end(), [&](const Gaze& x) { return x.node == node; });
    if (action == 0 || action == 5) {
        if (g == gazes_.end()) g = gazes_.insert(g, Gaze{});
        g->node = node;
        g->watches = g->looking = true;
    } else if ((action == 1 || action == 6) && g != gazes_.end()) {
        g->looking = false;
    }
}
bool Logic::claims(const original::Scene& scene, int node, ShotKind kind) const {
    return std::any_of(detectors_.begin(), detectors_.end(), [&](const Detector& d) {
        const int target = state_[std::size_t(d.target)].node;
        return data_.objects[std::size_t(d.detector)].type == Type::Hero && target >= 0 && shotMatches(d.event, kind) && scene.isBelow(node, target);
    });
}
void Logic::detect(const original::Scene& scene, const LogicInput& in) {
    for (Detector& d : detectors_) {
        const bool wasNow = d.now, wasBefore = d.before;
        const int from = data_.objects[std::size_t(d.detector)].type, to = data_.objects[std::size_t(d.target)].type;
        d.before = d.now;
        d.now = false;
        if (from == Type::Generator) {  // something it blew touches him
            const State& s = state_[std::size_t(d.detector)];
            const int node = state_[std::size_t(d.target)].node;
            if (s.active)
                for (const int g : s.generators) {
                    if (to == Type::Hero) d.now |= in.alive && particles[g].struckHero;
                    for (const int n : particles[g].struckNodes) d.now |= node >= 0 && scene.isBelow(n, node);
                }
        } else if (bossOf_[std::size_t(d.detector)] >= 0) {
            d.now = to == Type::Hero && bosses[std::size_t(bossOf_[std::size_t(d.detector)])]->happens(d.event);
        } else if (from == Type::Character || to == Type::Character) {
            d.now = detectCharacter(scene, in, d);
        } else if (to == Type::Hero) {
            d.now = in.alive && state_[std::size_t(d.detector)].active && inZone(scene, d.detector, in.feet);
        } else if (from == Type::Hero && in.alive) {
            const int node = state_[std::size_t(d.target)].node;
            if (node >= 0) {
                if (d.event == 0) d.now = in.standingOn >= 0 && scene.isBelow(in.standingOn, node);
                else if (d.event == 7 || d.event == 8) d.now = in.touches && in.touches(node);
                else if (d.event == 11) d.now = in.charging && in.touches && in.touches(node);
                else if (d.event == 15) d.now = in.hanging && in.touches && in.touches(node);  // hangs from it
                else if (d.event == 14) d.now = in.stomping && ((in.standingOn >= 0 && scene.isBelow(in.standingOn, node)) || (in.touches && in.touches(node)));
                else if (d.event == 10) {
                    const auto& m = scene.nodes[std::size_t(node)].world.m;
                    const Vec3 far = Vec3{m[3][0], m[3][1], m[3][2]} - in.waveAt;
                    d.now = in.wave > 0 && dot(far, far) <= in.wave * in.wave;
                }
                else
                    for (const LogicInput::Hit& h : in.hits)
                        d.now |= shotMatches(d.event, h.kind) && scene.isBelow(h.node, node);
            }
        }
        // Someone who arrives in a way out has to leave it first.
        if (arriving_ > 0 && d.now && from == Type::SceneTrigger) d.before = true;
        if (d.now != wasNow || d.before != wasBefore)
            for (const int r : d.rules) queue(r);
    }
}
void Logic::step(original::Scene& scene, const LogicInput& in, float dt) {
    // "Person. changé": for one step after Cyprien became SuperCyprien or back.
    // Orig: EvilTwin.exe 0x004AE1D2, 0x004AE96C (set), 0x004A9093 (cleared the next step)
    Hero h{in.alive, in.dead, in.super, in.grounded, in.sheltered, in.super != hero_.super, {}};
    // Only whether he stands, creeps or moves matters to the rules; finer would wake them every step.
    h.speed = in.speed > 0.2f ? 1.0f : in.speed > 0.01f ? 0.1f : 0.0f;
    h.flying = in.flying;
    if (in.inventory) {
        h.held = in.inventory->held;
        for (int t = 0; t < Item::Count; ++t) h.counts.push_back(in.inventory->count(t));
        h.counts.push_back(in.inventory->health);
    }
    if (!(h == hero_)) {
        hero_ = std::move(h);
        for (const int o : heroes_) changed(o);
    }
    arriving_ = std::max(0.0f, arriving_ - dt);
    now_ = &in;
    dt_ = dt;
    advance(dt);
    updateFilms(scene, in, dt);
    for (auto* faces : {&faces_, &heroFaces_})
        for (FacePlayer& f : *faces) f.step(dt);
    for (std::size_t i = 0; i < state_.size(); ++i) update(scene, int(i), in, dt);
    heroSpeed_ = heroAt_ && dt > 0 ? (in.feet.z - heroAt_->z) / dt : 0;
    heroAt_ = in.feet;
    if (!in.grounded) fallen_ = std::max(-heroSpeed_, 0.0f);
    for (Platform& p : platforms_)
        if (data_.objects[std::size_t(p.object)].type == Type::Seesaw) moveSeesaw(scene, p, in, dt);
        else movePlatform(p, dt);
    if (in.world) {
        const Character::Target him{in.feet, in.alive};
        bool striking = false;
        for (Character& c : characters) {
            c.step(him, *in.world, dt);
            striking |= c.state() == Character::Melee && c.alive();
            for (const std::uint32_t id : c.sounds()) soundRequests.push_back({SoundRequest::Play, id});
        }
        if (striking) {  // needs to know where their hands are
            pose(scene, 1);
            scene.updateWorld();
        }
        for (Character& c : characters) c.strike(scene, him);
        noticeCharacters();
        heroPoints_ = in.charging ? kChargePoints : in.points;
        for (const LogicInput::Hit& h : in.hits)
            if (h.character >= 0) heroPoints_ = std::max(heroPoints_, h.points);
    }
    bossShake_ = 0;
    for (auto& b : bosses) {
        Boss::World w = world(scene);
        b->step(w);
        bossShake_ += w.shake;
        for (const std::uint32_t id : b->sounds) soundRequests.push_back({SoundRequest::Play, id});
    }
    noticeBosses();
    heroEyes_ = in.feet + Vec3{0, 0, 150};
    if (ball_ >= 0 && (characters[std::size_t(ball_)].state() != Character::HeldByJoce || !in.alive)) endBall();
    particles.step(scene, in.world, in.alive ? &in.feet : nullptr, dt);
    if (screen_) screenParticles.step(*screen_, nullptr, nullptr, dt);
    bolts.step(scene, &in.feet, dt);
    detect(scene, in);
    // Rules that a rule sets off still run in this step.
    begun_.clear();
    pressUsed_ = false;
    for (std::size_t i = 0; i < queue_.size() && i < 20000; ++i) {
        const int index = queue_[i];
        const LogicRule& r = data_.rules[std::size_t(index)];
        if (holds(r)) {
            ++fired_;
            for (const LogicRule::Action& a : r.actions) {
                act(scene, a.object, a.index, a.source >= 0 ? property(a.source, a.property) : 0, a.source);
                if (events.transport) break;
            }
        }
        queued_[std::size_t(index)] = false;
        if (events.transport) break;
    }
    queue_.clear();
    std::fill(queued_.begin(), queued_.end(), false);

    usable_ = in.alive && heroActive_ && sign_.empty() && std::any_of(useRules_.begin(), useRules_.end(), [&](int k) {
        askingUse_ = true;
        const bool ok = holds(data_.rules[std::size_t(k)]);
        askingUse_ = false;
        return ok;
    });
    heroOff_ = heroActive_ || camera_ >= 0 || contest() || !shows_.empty() ? 0 : heroOff_ + dt;
    if (heroOff_ > kHeroOffLimit) {
        heroActive_ = true;
        for (const int o : heroes_) changed(o);
    }
    noticeCharacters();
    noticeBosses();
    now_ = nullptr;
    for (const Character& c : characters)
        if (c.root() >= 0) {
            const bool on = c.shown();
            if (visible[std::size_t(c.root())] != on && !filmed(c.root()))
                subtree(scene, c.root(), [&](std::size_t n) { visible[n] = on && !scene.nodes[n].name.starts_with("B.ombre"); });
        }
    moving_ = !shows_.empty() || !platforms_.empty() || std::any_of(characters.begin(), characters.end(), [](const Character& c) { return c.shown(); }) || !bosses.empty() || std::any_of(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.moved > 0; });
    if (moving_) {
        pose(scene, 1);
        scene.updateWorld();
    }
}

// ---- Objects ----
void Logic::setBiState(int object, bool on) {
    State& s = state_[std::size_t(object)];
    s.value = on;
    s.wanted = on;
    s.busy = false;
    s.time = 0;
    // Orig: EvilTwin.exe 0x004B3EB0
    const auto first = std::find_if(s.clips.begin(), s.clips.end(), [](int c) { return c >= 0; });
    if (first == s.clips.end()) return;
    hold(*first, first == s.clips.begin() && on && s.clips[2] < 0);
    play(s.clips[on ? 2 : 3]);
}
void Logic::setNState(int object, int state) {
    State& s = state_[std::size_t(object)];
    const int count = int(s.clips.size() / 3);
    s.value = s.goal = s.next = std::clamp(state, 0, std::max(count - 1, 0));
    s.busy = false;
    if (count == 0) return;
    // Orig: EvilTwin.exe 0x0048FE90
    const int* c = &s.clips[std::size_t(s.value) * 3];
    if (c[1] >= 0) { hold(c[1], false); play(c[1]); }
    else if (c[2] >= 0) hold(c[2], false);
    else hold(c[0], false);
}
void Logic::update(original::Scene& scene, int object, const LogicInput& in, float dt) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    switch (o.type) {
        case Type::Net: updateNet(scene, object, in, dt); break;
        case Type::BiState: {  // Orig: EvilTwin.exe 0x004B3C70, 0x004B3CC0, 0x004B3D90, 0x004B3D30
            const auto clip = [&](std::size_t i) { return i < s.clips.size() ? s.clips[i] : -1; };
            s.time += dt;
            if (s.busy) {
                const bool done = o.external ? s.time >= fadeTime(o) : !playing(clip(s.value ? 1 : 0));
                if (!done) break;
                s.busy = false;
                s.value = !s.value;
                s.time = 0;
                play(clip(s.value ? 2 : 3));
                changed(object, 3);
                changed(object, 1);
            } else if (s.active && bool(s.value) != s.wanted) {
                const int way = clip(s.value ? 1 : 0), rest = clip(3);
                if (!s.value && rest >= 0 && playing(rest) && !clips_[std::size_t(rest)].clip.loop) break;
                if ((o.u32(fourcc("abis"), 3) && way >= 0) || o.external) {
                    s.busy = true;
                    s.time = 0;
                    play(way);
                    changed(object, 3);
                } else {
                    s.value = s.wanted;
                    s.time = 0;
                    play(clip(s.value ? 2 : 3));
                    changed(object, 1);
                }
            } else if (s.value && o.u32(fourcc("abis"), 2) && s.time >= o.f32(fourcc("abis"), 0)) {
                s.wanted = false;
            }
            break;
        }
        case Type::NState: {  // Orig: EvilTwin.exe 0x0048FC40
            if (s.clips.empty() || (s.goal == s.value && !s.busy)) break;
            const bool up = s.goal > s.value;
            const int way = s.clips[std::size_t(s.value) * 3 + (up ? 2 : 0)];
            if (!s.busy) {
                s.busy = true;
                play(way);
                changed(object);
                break;
            }
            if (playing(way)) break;
            s.busy = false;
            s.value += up ? 1 : -1;
            s.goal = s.next;
            if (s.goal == s.value) play(s.clips[std::size_t(s.value) * 3 + 1]);
            changed(object);
            break;
        }
        case Type::Generator: updateGenerator(object, dt); break;
        case Type::Lamp: updateLamp(scene, object, dt); break;
        case Type::Lightning:  // "afxl": for a time?, seconds
            if (s.busy && o.u32(fourcc("afxl"), 0) && (s.time += dt) >= o.f32(fourcc("afxl"), 1)) act(scene, object, 3);
            break;
        case Type::Spawner: updateSpawner(object, dt); break;
        case Type::Rope: swingRope(object, in, dt); break;
        case Type::CameraShake: updateShake(object, dt); break;
        case Type::Animation: {
            const int c = s.clips.empty() ? -1 : s.clips[0];
            const bool now = playing(c), done = ended(c);
            if (now != s.busy || done != s.ended) {
                s.busy = now;
                s.ended = done;
                changed(object);
            }
            // Sounds at a frame of the clip, whoever plays it. Orig: EvilTwin.exe 0x004B2500 (load of "aan4")
            if (c < 0 || s.sounds.empty() || clips_[std::size_t(c)].track < 0) break;
            const Track& t = tracks_[std::size_t(clips_[std::size_t(c)].track)];
            if (t.clip != c || t.swept[0] == t.swept[1]) break;
            const bool back = clips_[std::size_t(c)].clip.backwards;
            for (std::size_t k = 0; k < s.sounds.size() && k < o.u32(fourcc("aan4"), 1); ++k) {
                const float sign = back ? -1.0f : 1.0f, from = sign * t.swept[0], to = sign * t.swept[1], at = sign * o.f32(fourcc("aan4"), 2 + k);
                if (t.wrapped ? at >= from || at < to : at >= from && at < to) soundRequests.push_back({SoundRequest::Play, s.sounds[k]});
            }
            break;
        }
        case Type::Sound: updateSound(object, dt); break;
        case Type::SoundGroup:  // Orig: EvilTwin.exe 0x00440E70
            if (!s.active || !s.busy) break;
            s.time += dt;
            {
                const float all = s.wait, share = all > 0 ? std::min(s.time / all, 1.0f) : 1.0f;
                const std::uint32_t group = o.reference(fourcc("CGS\xC4"));
                const float v = s.volumeFrom + (s.fade - s.volumeFrom) * share;
                groupVolumes_[group] = v;
                soundRequests.push_back({SoundRequest::Group, group, v});
                if (share >= 1) s.busy = false;
            }
            break;
        case Type::Timer:  // 0 off, 1 running, 2 paused, 3 done (for one step)
            if (s.value == 3) { s.value = 0; s.time = 0; changed(object); }
            else if (s.value == 1 && s.active && (s.time += dt) >= o.f32(fourcc("atim"), 0)) { s.value = 3; changed(object); }
            break;
        case Type::Camera:  // 0 off, 1 started, 2 running, 3 done
            if (s.value == 3) { s.value = 0; changed(object); }
            else if (s.value == 1) { s.value = 2; s.time = 0; changed(object); }
            else if (s.value == 2 && o.u32(fourcc("aca2"), 1) && (s.time += dt) >= o.f32(fourcc("aca2"), 2)) {
                s.value = 3;
                if (camera_ == object) camera_ = -1;
                changed(object);
            }
            break;
        case Type::Cinematic:
            // Films that are in this file run in updateFilms(). Of others only what they announce
            // happens, one after the other, when the screen has turned black.
            if (!s.busy || data_.film(o.uid) || fading()) break;
            if (s.goal < int(s.nodes.size())) {
                s.value = s.nodes[std::size_t(s.goal++)];
            } else {
                s.busy = false;
                s.ended = true;
                toCheckPoint(scene);
            }
            changed(object);
            break;
        case Type::Bonus:
            if (s.ended) { s.busy = true; s.ended = false; changed(object); }
            else if (s.busy) { s.busy = false; changed(object); }
            break;
        case Type::TrigPhys:  // Orig: EvilTwin.exe 0x00496280
            // Only those marked in "atg2" stop by themselves, after the time in "atgp". Orig: 0x00495F00
            if (s.busy && o.u32(fourcc("atg2"), 0) && (s.time += dt) >= o.f32(fourcc("atgp"), 4)) { s.busy = false; changed(object); }
            break;
        case Type::Teleport: {
            const bool now = in.alive && s.active && inZone(scene, object, in.feet);
            s.time = now ? s.time + dt : -1;
            if (now && !s.busy && s.time >= o.f32(fourcc("atgt"), 0)) { s.busy = true; act(scene, object, 2); }
            if (!now) { s.busy = false; s.time = 0; }
            break;
        }
        case Type::CheckPoint:
            for (std::size_t k = 0; s.active && in.alive && k < s.nodes.size(); ++k) {
                if (s.nodes[k] < 0) continue;
                const auto& m = scene.nodes[std::size_t(s.nodes[k])].world.m;
                const Vec3 at{m[3][0], m[3][1], m[3][2]};
                if (int(k) == s.value && checkPoint_ >= 0) continue;
                if (length(in.feet - at) > o.f32(fourcc("ack2"), 3 + 3 * k)) continue;
                s.value = int(k);
                if (checkPoint_ >= 0 && !s.sounds.empty()) soundRequests.push_back({SoundRequest::Play, s.sounds[0]});
                checkPoint_ = s.nodes[k];
                changed(object);
            }
            break;
        case Type::Control:
            if (bool(s.value) != in.action || s.goal != in.pedal || s.busy != in.fireLetGo) { s.value = in.action; s.goal = in.pedal; s.busy = in.fireLetGo; changed(object); }
            break;
        case Type::Helm: case Type::Propellers:
            for (Game& g : games_) if (g.object == object) updateGame(g, dt);
            break;
        case Type::WineCellar:
            for (Cellar& c : cellars_) if (c.object == object) updateCellar(scene, c, in, dt);
            break;
        case Type::Mesh:
            if (s.goal != 0) {  // fading
                const float time = std::max(o.f32(fourcc("amsh"), 0) / 1000, 0.01f);
                s.time = std::min(s.time + dt / time, 1.0f);
                const float a = s.goal > 0 ? s.time : 1 - s.time;
                if (s.node >= 0) subtree(scene, s.node, [&](std::size_t n) { opacity[n] = a; });
                if (s.time >= 1) {
                    if (s.goal < 0 && s.node >= 0) subtree(scene, s.node, [&](std::size_t n) { visible[n] = false; });
                    s.goal = 0;
                    changed(object);
                }
            }
            break;
        default: break;
    }
}
void Logic::subtree(const original::Scene& scene, int node, const std::function<void(std::size_t)>& f) const {
    for (std::size_t i = std::size_t(node); i < scene.nodes.size(); ++i)  // parents come first
        if (scene.isBelow(int(i), node)) f(i);
}
void Logic::saved() {
    heroActive_ = true;
    for (const int o : heroes_) changed(o);
}
std::uint32_t Logic::heroProperty(int p) const {
    switch (p) {
        case 0: return heroActive_;
        case 1: return std::uint32_t(heroPoints_);
        case 2: return std::bit_cast<std::uint32_t>(hero_.speed);  // "Vitesse Reelle"
        case 5: return hero_.changed;
        case 6: return !hero_.alive;  // "Invisible": only death sets it. Orig: EvilTwin.exe 0x004A7ACF, 0x004A7E06, 0x004A7FC9
        case 7: return hero_.dead;
        case 8: if (ball_ >= 0) return 18; if (hero_.flying) return 19;  // 18: rolls in the ball, 19: flies the plane
             if (now_ && (now_->aiming || std::any_of(now_->hits.begin(), now_->hits.end(), [](const LogicInput::Hit& h) { return !h.trap; }))) return 8; return hero_.alive ? (hero_.grounded ? 1 : 2) : 0;
        case 9: return hero_.sheltered;
        case 14: return !hero_.super;
        case 15: return std::uint32_t(hero_.held);  // the object in his hand, or -1. Orig: EvilTwin.exe 0x00445A50
        case 52: return hero_.counts.empty() ? 0 : std::uint32_t(hero_.counts.back());
        default: break;
    }
    const int item = itemOfProperty(p);
    return item >= 0 && item + 1 < int(hero_.counts.size()) ? std::uint32_t(hero_.counts[std::size_t(item)]) : 0;
}
std::uint32_t Logic::property(int object, int p) const {
    const LogicObject& o = data_.objects[std::size_t(object)];
    const State& s = state_[std::size_t(object)];
    if (o.type == Type::Hero) return heroProperty(p);
    if (o.type == Type::Control) {  // 10, 11: the button to use things, held and just pressed; 123, 125: pedalling
        if (p == 10 || p == 11) return askingUse_ || (s.value && !pressUsed_);
        if (p == 14) return s.busy;  // "Atk#1 JOff", as CtrlCfg.kfg numbers them
        return p == 123 || p == 125 ? std::uint32_t(s.goal) : 0;
    }
    if (const int k = characterOf_[std::size_t(object)]; k >= 0) {
        const Character& c = characters[std::size_t(k)];
        switch (p) {
            case 0: return c.active();
            case 1: return c.joceDone();
            case 3: return std::uint32_t(c.attackDamage());
            case 4: return std::uint32_t(c.touchDamage());
            case 7: return std::uint32_t(c.milestone());
            case 9: return std::uint32_t(c.life());
            case 10: return c.awake();
            case 11: return std::uint32_t(c.state());
            default: return 0;
        }
    }
    if (const int k = bossOf_[std::size_t(object)]; k >= 0) return bosses[std::size_t(k)]->property(p);
    if (p == 0) return s.active;
    switch (o.type) {
        case Type::Helm: case Type::Propellers:
            for (const Game& g : games_)
                if (g.object == object) return std::uint32_t(p == 1 ? int(g.contest.state()) : p == 2 ? g.contest.difficulty() : p == 3 && g.contest.finished());
            return 0;
        case Type::WineCellar:
            for (const Cellar& c : cellars_)
                if (c.object == object) return p == 1 ? c.won : p == 2 || p == 3 ? std::uint32_t(c.grapes[p - 2].state) : 0;
            return 0;
        case Type::MessageBox: return p == 3 || p == 4 ? std::uint32_t(s.value) : 0;
        case Type::Text: return p == 1 ? std::uint32_t(object) : 0;  // which one; see act()
        case Type::BiState: return p == 1 ? std::uint32_t(s.value) : p == 3 ? s.busy : p == 4 ? o.u32(fourcc("abi0"), 0) : 0;
        case Type::Trigger: return p == 1 ? o.u32(fourcc("atrg"), 0) : 0;
        case Type::Bool: case Type::Int: case Type::Timer: case Type::Camera: case Type::Game: case Type::CheckPoint:
            if (p == 1) return std::uint32_t(s.value);
            if (o.type == Type::Timer && p == 2) return bits(100 * s.time / std::max(o.f32(fourcc("atim"), 0), 0.001f));
            return 0;
        case Type::NState: return std::uint32_t(p == 1 ? s.value : p == 2 ? int(s.busy) : p == 3 ? s.goal : 0);
        case Type::Animation: return p == 2 ? s.ended : p == 3 ? s.busy : 0;
        case Type::Cinematic: return p == 1 ? s.ended : p == 2 ? s.busy : p == 4 ? std::uint32_t(s.value) : 0;
        case Type::TrigPhys: return p == 2 ? s.busy : 0;
        case Type::Rope: return p == 1 ? s.ended : p == 2 ? o.u32(fourcc("aecl"), 9) : p == 3 && s.busy;
        case Type::CameraShake: return p == 1 ? o.u32(fourcc("acsh"), 0) : 0;
        case Type::Lamp: return p == 1 ? o.u32(fourcc("alu2"), std::size_t(11 * s.value + 1)) : p == 2 ? std::uint32_t(s.value) : 0;
        case Type::Generator: return p == 1 ? s.busy : p == 2 ? s.ended : p == 3 ? o.u32(fourcc("age5"), 0) : 0;
        case Type::Conveyor: return p == 2 ? std::uint32_t(s.value) : 0;
        case Type::Sound: return p == 1 ? s.busy : p == 2 ? s.fading > 0 : p == 3 && s.fading < 0;
        case Type::Bonus: return p == 2 ? std::uint32_t(s.value) : p == 4 ? s.busy : 0;
        case Type::Mesh:
            if (p == 6) return o.u32(fourcc("ams1"), 0);
            if (s.node < 0) return 0;
            return p == 1 ? visible[std::size_t(s.node)] : p == 2 ? solid[std::size_t(s.node)] : 0;
        default: return p == 1 && s.busy;  // lamps, lightning: on
    }
}
void Logic::setProperty(original::Scene& scene, int object, int p, std::uint32_t v) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (const int k = characterOf_[std::size_t(object)]; k >= 0) {
        Character& c = characters[std::size_t(k)];
        if (p == 0 && (v != 0) != c.active()) v ? c.activate() : c.deactivate();
        else if (p == 9) c.setLife(int(v));
        noticeCharacters();
        return;
    }
    if (const int k = bossOf_[std::size_t(object)]; k >= 0) {
        Boss::World w = world(scene);
        bosses[std::size_t(k)]->setProperty(p, v, w);
        noticeBosses();
        return;
    }
    if (p == 0) {
        s.active = v != 0;
        if (o.type == Type::Lamp) switchLamp(scene, object, s.active);
    }
    else if (o.type == Type::WineCellar) { for (Cellar& c : cellars_) if (c.object == object && p == 1) c.won = v != 0; }
    else if (o.type == Type::Cinematic && p == 1) s.ended = v != 0;  // seen: it is not shown again
    else if (o.type == Type::BiState && p == 1) setBiState(object, v != 0);
    else if (o.type == Type::NState && p == 1) setNState(object, int(v));
    else if (o.type == Type::Mesh && p == 1 && s.node >= 0) subtree(scene, s.node, [&](std::size_t n) { visible[n] = v != 0; });
    else if (o.type == Type::Mesh && p == 2 && s.node >= 0) subtree(scene, s.node, [&](std::size_t n) { solid[n] = v != 0; });
    else if (o.type == Type::Bonus && p == 2) { s.value = v != 0; bonusChanges.emplace_back(o.uid, v != 0); }
    else if (o.type == Type::Lamp && p == 2) { s.value = v != 0; s.busy = false; }
    else if (p == 1 && o.type != Type::Lamp) s.value = int(v);
    changed(object);
}
void Logic::act(original::Scene& scene, int object, int action, std::uint32_t value, int source) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (const int k = characterOf_[std::size_t(object)]; k >= 0) {  // the names are in docs/ENTITIES.md
        Character& c = characters[std::size_t(k)];
        const int points = std::clamp(std::int32_t(value), 0, 1000);
        switch (action) {
            case 0: c.activate(); break;
            case 1: c.deactivate(); break;
            case 2: c.holdByJoce(); break;
            case 3: c.hit(Character::HitVince, 0); break;
            case 4: c.hit(Character::Hit, points); break;
            case 5: c.hit(Character::HitFire, points); break;
            case 6: c.hit(Character::HitShock, points); break;
            case 7: c.releaseByJoce(); break;
            case 9: c.endShock(); break;
            case 10: c.loseLife(points); break;
            case 12: c.win(); break;
            case 13: c.setLooking(false); break;
            case 14: c.setLooking(true); break;
            case 15: c.shock(points); break;
            case 16: c.hit(Character::Thrown, points); break;
            case 17: c.die(); break;
            case 19: c.setPaused(true); break;
            case 20: c.setPaused(false); break;
            case 21: c.setRespawn(true); break;
            case 22: c.setRespawn(false); break;
            case 23: c.alarm(); break;
            default: break;
        }
        noticeCharacters();
        return;
    }
    if (const int k = bossOf_[std::size_t(object)]; k >= 0) {
        Boss::World w = world(scene);
        bosses[std::size_t(k)]->act(action, value, w);
        noticeBosses();
        return;
    }
    if (o.type == Type::LookAt) {
        watch(scene, object, action);
        return;
    }
    if (o.type == Type::Cinematic) {
        // Orig: EvilTwin.exe 0x0045BF00 (start), 0x0045BFC0 (stop), 0x0045C040 (cut)
        const original::Film* film = data_.film(o.uid);
        if (action == 0 && s.active && !s.busy) {
            s.busy = true;
            s.ended = false;
            s.goal = 0;
            s.value = -1;
            s.time = 0;
            begun_.push_back(object);
            if (film && !film->events.empty()) startFilm(scene, object, *film, now_);
        }
        // The press that starts a film does not cut it as well, nor the other way round.
        else if ((action == 1 || (action == 4 && std::find(begun_.begin(), begun_.end(), object) == begun_.end())) && s.busy) {
            pressUsed_ |= action == 4;
            stopFilm(scene, object);
        }
        else if (action == 5) s.value = int(value);
        else if (action == 2 || action == 3) s.active = action == 2;
        changed(object);
        return;
    }
    if (o.type == Type::Hero) {
        const int damage = std::clamp(std::int32_t(value), 0, 100);
        switch (action) {
            case 0: heroActive_ = true; break;
            case 1: case 21: heroActive_ = false; break;
            // Orig: EvilTwin.exe 0x004A4220, 0x004A4310, 0x004A4400, 0x004A4460, 0x004A4520, 0x004A44C0
            case 5: case 6: events.damage = std::max(events.damage, 1); events.hitBy = action; break;
            case 7:
                // The original gives him the push whether the zone is on or not (0x004AF120). Those that a
                // rule switches on are kept still until it has, so that a fan that is off stays off. Of the
                // others only those that mostly lift: with our movement, the current under the pool of the
                // giant root swept him past the way out and out of the level.
                if (source >= 0 && data_.objects[std::size_t(source)].type == Type::TrigPhys) {
                    const LogicObject& t = data_.objects[std::size_t(source)];
                    const Vec3 push{t.f32(fourcc("atgp"), 0), t.f32(fourcc("atgp"), 1), t.f32(fourcc("atgp"), 2)};
                    const bool lifts = push.z >= std::max(std::fabs(push.x), std::fabs(push.y));
                    if (state_[std::size_t(source)].busy || (lifts && !switched(source))) force_ = push;
                }
                if (source >= 0 && characterOf_[std::size_t(source)] >= 0) force_ = characters[std::size_t(characterOf_[std::size_t(source)])].breath();
                break;
            case 8: force_ = {}; break;
            case 9:  // into the bubble. Orig: EvilTwin.exe 0x004AAEB0
                if (const int k = source >= 0 ? characterOf_[std::size_t(source)] : -1; k >= 0 && ball_ < 0 && hero_.alive) {
                    ball_ = k;
                    for (const int hero : heroes_) changed(hero);
                }
                break;
            case 10: leaveBall(); break;
            case 18:  // the wind that carries Steph's plane. Orig: EvilTwin.exe 0x004A4140, 0x004A41F0
                if (source >= 0 && data_.objects[std::size_t(source)].type == Type::TrigPhys) {
                    const LogicObject& t = data_.objects[std::size_t(source)];
                    planeWind_ = Vec3{t.f32(fourcc("atgp"), 0), t.f32(fourcc("atgp"), 1), t.f32(fourcc("atgp"), 2)} * 0.1f;
                }
                break;
            case 19: planeWind_ = {}; break;
            case 11: case 12: case 13: case 14: events.damage = std::max(events.damage, damage); events.hitBy = action; break;
            case 16: events.die = HeroDeath::Way::Ground; break;
            case 25: events.die = HeroDeath::Way::Water; break;
            case 29: events.die = HeroDeath::Way::Fall; break;
            case 22: conveyor_ = source; break;
            case 23: conveyor_ = -1; break;
            case 50: return;  // his animation; the net itself throws him up
            case 17:  // what a bonus holds, without going there
                for (const original::SceneBonus& b : scene.bonuses)
                    if (source >= 0 && b.uid == data_.objects[std::size_t(source)].uid) events.items.emplace_back(b.type, b.amount);
                break;
            case 47: events.superOnly = false; break;
            case 69: events.superOnly = true; break;
            case 49: events.super = !events.super.value_or(hero_.super); break;
            case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39: case 40: case 41: case 42:
                if (heroActive_) events.effects.push_back(action);
                break;
            case 43: events.mayAim = true; break;  // Orig: EvilTwin.exe 0x004A4B40, 0x004A4B60
            case 44: events.mayAim = false; break;
            case 67: events.mayShoot = false; break;
            case 68: events.mayShoot = true; break;
            case 48: events.emptyHand = true; break;
            case 24: events.stopPlane = true; break;
            default:
                if (const int item = itemOfAction(action)) events.items.emplace_back(std::abs(item), item > 0 ? 1 : -1);
                break;
        }
        if (action <= 1 || action == 21) changed(object);
        return;
    }
    if (o.type == Type::SaveScreen) {  // 10: to save; 5, 6: open and close
        if (action == 10) events.save = true;
        return;
    }
    if (action == 0 || action == 1) {
        const bool woken = action == 0 && !s.active;
        s.active = action == 0;
        if (o.type == Type::Lamp) switchLamp(scene, object, s.active);
        if (o.type == Type::Sound && woken && o.u32(fourcc("asnd"), autoStart(o))) soundAct(object, 2, 0);
        if (o.type == Type::Conveyor) s.value = s.active;
        changed(object);
        return;
    }
    switch (o.type) {
        case Type::BiState:  // Orig: EvilTwin.exe 0x004B3B60, 0x004B3C00
            if (action == 4) action = s.value ? 3 : 2;
            if (action == 2 || action == 3) s.wanted = action == 2;  // also on the way, and when it is off
            return;
        case Type::Sound: case Type::SoundGroup: soundAct(object, action, value); return;
        case Type::Helm: case Type::Propellers:  // Orig: EvilTwin.exe 0x0045DF30 (start)
            for (Game& g : games_) {
                if (g.object != object) continue;
                switch (action) {
                    case 2: g.contest.start(); turn(s.clips[o.type == Type::Helm ? 3 : 2], 0); turn(s.clips[o.type == Type::Helm ? 4 : 3], 0); break;
                    case 3: g.contest.abandon(); return;
                    case 5: g.contest.pedal(std::int32_t(value)); return;
                    case 7: g.contest.setDifficulty(std::int32_t(value)); break;
                    case 8: g.contest.harder(); break;
                    default: return;  // 4: the animation of the hero, 6: a second player
                }
            }
            break;
        case Type::WineCellar:
            for (Cellar& c : cellars_) {
                if (c.object != object) continue;
                if (action == 4) c.go = true;
                if ((action == 2 || action == 3) && c.grapes[action - 2].state == 1) { c.grapes[action - 2].state = 2; c.go = true; stop(c.grapes[action - 2].clip); }
            }
            break;
        case Type::HelpBook:  // Orig: EvilTwin.exe 0x004433D0 and following; 10-19 are texts for the training
            if (action >= 0 && action < 10) events.notes |= 1u << action;
            return;
        case Type::MessageBox: {
            if (action != 9 || source < 0 || data_.objects[std::size_t(source)].type != Type::Text) return;
            const auto d = data_.objects[std::size_t(source)].data.find(fourcc("atxt"));  // length, letters, 0
            if (d == data_.objects[std::size_t(source)].data.end() || d->second.size() < 5) return;
            sign_.assign(reinterpret_cast<const char*>(d->second.data()) + 4, d->second.size() - 4);
            sign_.resize(std::strlen(sign_.c_str()));
            s.value = !sign_.empty();
            break;
        }
        case Type::Bool: s.value = action == 2; break;
        case Type::Int: s.value = action == 2 ? s.value + 1 : action == 3 ? s.value - 1 : std::int32_t(value); break;
        case Type::Timer:
            if (action == 2) { s.value = 1; s.time = 0; }
            else if (action == 3) { s.value = 0; s.time = 0; }
            else if (action == 4 && s.value == 1) s.value = 2;
            else if (action == 5 && s.value == 2) s.value = 1;
            break;
        case Type::Camera:
            if (action == 2) { s.value = 1; s.time = 0; camera_ = object; }
            else { s.value = 0; if (camera_ == object) camera_ = -1; }
            break;
        case Type::NState: {  // Orig: EvilTwin.exe 0x0048FA40, 0x0048FA80
            const int wanted = s.goal + (action == 2 ? 1 : -1);
            if (!s.active || wanted < 0 || wanted >= int(s.clips.size() / 3)) return;
            s.next = wanted;
            if (!s.busy) s.goal = s.next;
            break;
        }
        case Type::Animation:
            if (s.clips.empty() || !s.active) return;
            if (action == 6) play(s.clips[0]);
            else if (action == 7) stop(s.clips[0]);
            else if (action == 8) hold(s.clips[0], false);
            break;
        case Type::Mesh: {
            if (s.node < 0) return;
            const auto shown = [&](bool v) { subtree(scene, s.node, [&](std::size_t n) { visible[n] = v; }); };
            const auto collides = [&](bool v) { subtree(scene, s.node, [&](std::size_t n) { solid[n] = v; }); };
            switch (action) {
                case 2: shown(true); break;
                case 3: shown(false); break;
                case 4: case 12: collides(true); break;
                case 5: case 13: collides(false); break;
                // "Col Part", "Decol Part": for what flies, the shots. Orig: the hole in the boss of the classroom
                case 8: case 9: subtree(scene, s.node, [&](std::size_t n) { shootable[n] = action == 8; }); break;
                case 10: case 11: subtree(scene, s.node, [&](std::size_t n) { unseen[n] = action == 11; }); break;  // "Col Cam", "Decol Cam"
                case 6: s.goal = -1; s.time = 0; break;
                case 7: s.goal = 0; subtree(scene, s.node, [&](std::size_t n) { opacity[n] = 1; }); break;
                case 14: s.goal = 1; s.time = 0; shown(true); subtree(scene, s.node, [&](std::size_t n) { opacity[n] = 0; }); break;
                default: return;
            }
            break;
        }
        case Type::Net:  // comes on (3) and off (4); see updateNet
            if (action != 3 && action != 4) break;
            s.busy = action == 3;
            s.wanted = false;
            s.time = 0;
            return;
        case Type::Platform:  // steps on (3) and off (4)
            if (action == 3) {
                s.depthFrom = s.depth;
                s.depthTo = o.f32(fourcc("apl3"), 0);
                s.sinking = 1;
            } else if (action == 4) {
                s.depthFrom = s.depth;
                s.sinking = 2;
            }
            s.sink = 0;
            return;
        case Type::TrigPhys:
            s.busy = action == 2;
            s.time = 0;
            break;
        case Type::SceneTrigger: {
            const int m = int(o.u32(fourcc("atgs"), 0)), l = int(o.u32(fourcc("atgs"), 1));
            if (action == 2 && s.active && m >= 0 && l >= 0) events.transport = Transport{m, l, int(o.u32(fourcc("ats2"), 0))};
            return;
        }
        case Type::Teleport:
            if (action == 2) events.teleport = Vec3{o.f32(fourcc("atgt"), 1), o.f32(fourcc("atgt"), 2), o.f32(fourcc("atgt"), 3)};
            return;
        case Type::Bonus:
            if (action != 3) return;  // taking it is up to the game
            s.value = 1;
            bonusChanges.emplace_back(o.uid, true);
            break;
        case Type::Lamp:  // to the second state, and back. Orig: EvilTwin.exe 0x00492020, 0x00492050
            if (s.busy || s.value != action - 2) return;
            s.busy = true;
            s.fade = 0;
            return;
        case Type::Generator:
            generatorAct(object, action);
            return;
        case Type::Lightning:
            if (action == 4 && s.bolt >= 0) bolts.aim(s.bolt, Bolts::kHero);  // the levels only ever aim it at him
            if (action != 2 && action != 3) return;
            s.time = 0;
            if (s.busy == (action == 2)) return;
            s.busy = action == 2;
            if (s.bolt >= 0) s.busy ? bolts.on(s.bolt) : bolts.off(s.bolt);
            break;
        case Type::Trail:  // on, off, start, stop
            if (s.trail >= 0 && action >= 0 && action <= 3) trailsOn[std::size_t(s.trail)] = action % 2 == 0;
            return;
        case Type::Rope:  // start, stop
            if (action != 3 && action != 4) return;
            s.busy = action == 3;
            s.ended = false;
            if (s.bolt >= 0) s.busy ? bolts.on(s.bolt) : bolts.off(s.bolt);
            break;
        case Type::Seesaw:  // steps on, off
            if (action != 2 && action != 3) return;
            s.busy = action == 2;
            if (s.busy) s.swinging = false;
            break;
        case Type::CameraShake:
            if (action != 2 && action != 3) return;
            s.busy = action == 2;
            s.time = s.wait = 0;
            shake_ = 0;
            return;
        case Type::Conveyor:
            if (action == 2) s.value = 1;
            else if (action == 3) s.value = 0;
            else if (action == 4 || action == 5) s.value = action - 3;
            break;
        case Type::CheckPoint:
            if (action != 3 || value >= s.nodes.size() || s.nodes[value] < 0) return;
            s.value = int(value);
            checkPoint_ = s.nodes[value];
            // One film ends with him at another place than where it began.
            for (std::size_t i = 0; i < state_.size(); ++i)
                if (data_.objects[i].type == Type::Cinematic && state_[i].busy) afterFilm_ = checkPoint_;
            break;
        default:  // ropes
            if (action == 2) s.busy = true;
            else if (action == 3) s.busy = false;
            break;
    }
    changed(object);
}
// ---- The three trials ----
void Logic::show(int index, float share) {
    if (index < 0 || clips_[std::size_t(index)].track < 0) return;
    const original::Clip& c = clips_[std::size_t(index)].clip;
    Track& t = tracks_[std::size_t(clips_[std::size_t(index)].track)];
    if (t.clip != index || !t.posed) t.previous = c.start;
    t.clip = index;
    t.frame = c.start + c.length * std::clamp(share, 0.0f, 1.0f);
    t.playing = false;
    t.posed = true;
    t.moved = 2;
}
// At this speed; the sounds of the wheels listen to whether the clip plays.
void Logic::turn(int index, float fps) {
    if (index < 0) return;
    clips_[std::size_t(index)].clip.segments[0].fps = fps;
    if (!playing(index)) play(index);
}
void Logic::mix(const int (&clips)[2], float value) {
    if (clips[0] < 0 || clips[1] < 0 || clips_[std::size_t(clips[0])].track < 0) return;
    if (!playing(clips[0])) play(clips[0]);
    Track& t = tracks_[std::size_t(clips_[std::size_t(clips[0])].track)];
    if (clips_[std::size_t(clips[1])].track != clips_[std::size_t(clips[0])].track) return;
    if (t.mixed < 0) t.mixedFrame = clips_[std::size_t(clips[1])].clip.start;
    t.mixed = clips[1];
    t.weight = std::clamp(value / 100, 0.0f, 1.0f);
}
// Orig: EvilTwin.exe 0x0045E720, 0x0045D380
void Logic::updateGame(Game& g, float dt) {
    const Contest::State before = g.contest.state();
    const bool finished = g.contest.finished();
    if (before != Contest::Running) return;
    g.contest.step(dt, [this] { return random(); });
    const Contest& c = g.contest;
    const std::vector<int>& clip = state_[std::size_t(g.object)].clips;
    mix(g.blend, c.opponentPower());
    int wheels = 2;
    if (data_.objects[std::size_t(g.object)].type == Type::Helm) {
        show(clip[0], 1 - c.balance() / 100);
        show(clip[1], 1 - c.balance() / 100);
        show(clip[2], c.balance() / 100);
        wheels = 3;
    } else {
        const float both = c.speed() + c.opponentSpeed();
        show(clip[0], both > 0 ? c.speed() / both * c.power() / 100 : 0.5f);
        show(clip[1], both > 0 ? c.opponentSpeed() / both * c.opponentPower() / 100 : 0.5f);
        show(clip[4], c.share(false));
        show(clip[5], c.share(true));
    }
    turn(clip[std::size_t(wheels)], c.opponentPower() * 0.15f);
    turn(clip[std::size_t(wheels) + 1], c.power() * 0.15f);
    if (c.state() != before) { stop(clip[std::size_t(wheels)]); stop(clip[std::size_t(wheels) + 1]); }
    if (c.state() != before || c.finished() != finished) changed(g.object);
}
const Contest* Logic::contest() const {
    for (const Game& g : games_)
        if (g.contest.state() == Contest::Running) return &g.contest;
    return nullptr;
}
// Orig: EvilTwin.exe 0x0045F5D0 (step), 0x0045F440 (what a grape runs into), 0x0045F230 (crushed)
void Logic::updateCellar(original::Scene& scene, Cellar& c, const LogicInput& in, float dt) {
    constexpr float kReach = 30;  // up and down
    constexpr float kSplash = 0.5f;  // own value: the original waits for the splash on the picture
    constexpr float kFrames = 40;    // per second, by which the original counts here
    for (auto& g : c.grapes) {
        const int before = g.state;
        const auto crushed = [&] {
            if (!in.world) return false;
            const auto& m = scene.nodes[std::size_t(g.node)].world.m;
            const Vec3 feet = Vec3{m[3][0], m[3][1], m[3][2] - c.radius - kReach} * 0.01f;
            for (const CollisionWorld::Mover& w : in.world->movers) {
                if (!w.enabled || w.node < 0 || !visible[std::size_t(w.node)]) continue;
                if (std::none_of(c.crushers.begin(), c.crushers.end(), [&](int k) { return scene.isBelow(w.node, k); })) continue;
                if (w.mesh->overlaps(feet - w.offset, {c.radius * 0.01f, 2 * (c.radius + kReach) * 0.01f})) return true;
            }
            return false;
        };
        const auto end = [&](int state) {
            g.state = state;
            g.rest = kSplash;
            c.go = true;
            stop(g.clip);
        };
        if (g.state == 0) {
            if (c.go) {
                c.go = false;
                if (!c.won) {
                    clips_[std::size_t(g.clip)].segment = 0;
                    play(g.clip);
                    g.state = 1;
                }
                g.arrived = false;
            }
        } else if (g.state == 1) {
            const int part = clips_[std::size_t(g.clip)].segment;
            if (part == 2) g.arrived = true;
            if (g.arrived && (part != 2 || !playing(g.clip))) { ++c.score; end(3); }
            else if (crushed()) end(2);
        } else if ((g.rest -= dt) <= 0) {
            g.state = 0;
            hold(g.clip, false);
            if (c.score >= c.needed) { c.won = true; changed(c.object, 1); }
        }
        if (g.state != before) changed(c.object, &g == &c.grapes[0] ? 2 : 3);
    }
    const float to = c.low + (c.high - c.low) * std::min(float(c.score) / float(std::max(c.needed, 1)), 1.0f);
    if (c.level < to) c.level = std::min(c.level + c.rise * kFrames * kFrames * dt, to);
}

// Not in the original, which leaves it to the player to find out.
std::vector<int> Logic::targets() const {
    std::vector<int> out;
    for (const Cue& c : cues_) {
        const Boss& b = *bosses[std::size_t(bossOf_[std::size_t(c.boss)])];
        if (!b.active() || !b.vulnerable(c.action)) continue;
        const auto& p = data_.rules[std::size_t(c.rule)].properties;
        if (!std::all_of(p.begin(), p.end(), [&](const LogicRule::Property& q) {
                const LogicObject& o = data_.objects[std::size_t(q.object)];
                if (o.type != Type::Hero) return original::compareProperty(q.op, property(q.object, q.index), q.value);
                if (q.index != 15) return true;  // what he does at the moment does not matter
                const std::size_t item = std::size_t(q.value) + 12;
                return (item < hero_.counts.size() && hero_.counts[item] > 0) == (q.op == 14);
            }))
            continue;
        const int target = bossOf_[std::size_t(c.target)];
        const int node = target >= 0 ? bosses[std::size_t(target)]->root() : state_[std::size_t(c.target)].node;
        if (node >= 0 && std::find(out.begin(), out.end(), node) == out.end()) out.push_back(node);
    }
    for (const auto& b : bosses)
        if (const int node = b->active() ? b->target() : -1; node >= 0) out.push_back(node);
    return out;
}
std::vector<Logic::Exit> Logic::exits(const original::Scene& scene, bool open) const {
    std::vector<Exit> out;
    for (std::size_t i = 0; i < state_.size(); ++i) {
        if (data_.objects[i].type != Type::SceneTrigger || state_[i].zone < 0 || (open && !state_[i].active)) continue;
        const original::SceneZone& z = scene.zones[std::size_t(state_[i].zone)];
        out.push_back({z.node >= 0 ? transformPoint(z.centre, scene.nodes[std::size_t(z.node)].world) : z.centre,
                       int(data_.objects[i].u32(fourcc("atgs"), 0)), int(data_.objects[i].u32(fourcc("atgs"), 1)), state_[i].zone});
    }
    return out;
}
void Logic::closeSign() {
    sign_.clear();
    for (std::size_t i = 0; i < state_.size(); ++i)
        if (data_.objects[i].type == Type::MessageBox && state_[i].value) { state_[i].value = 0; changed(int(i)); }
}

// "alu2": two states of 11 values: time to fade to it, flickers?, at random?, least, most, period,
// strength, coloured?, red, green, blue.
// Orig: EvilTwin.exe 0x00491B00 (order), 0x004923F0 (on), 0x00491FA0 (off), 0x004924C0 (update),
// 0x004920D0 (flicker), 0x004922B0 (fade)
void Logic::switchLamp(original::Scene& scene, int object, bool on) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (s.lamp < 0) return;
    original::SceneLight& l = scene.lamps[std::size_t(s.lamp)];
    visible[std::size_t(s.node)] = l.on = on;
    const bool coloured = on && o.u32(fourcc("alu2"), 7);
    for (std::size_t a = 0; a < 3; ++a) l.color[a] = coloured ? o.f32(fourcc("alu2"), 8 + a) : s.lampColor[a];
}
void Logic::updateLamp(original::Scene& scene, int object, float dt) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (!s.active || s.lamp < 0) return;
    original::SceneLight& l = scene.lamps[std::size_t(s.lamp)];
    enum { FadeTime, Flickers, Random, Least, Most, Period, Strength, Coloured, Red };
    const auto number = [&](int state, int k) { return o.f32(fourcc("alu2"), std::size_t(11 * state + k)); };
    const auto flag = [&](int state, int k) { return o.u32(fourcc("alu2"), std::size_t(11 * state + k)) != 0; };
    if (flag(s.value, Flickers)) {
        const float period = std::max(number(s.value, Period), 0.001f), least = number(s.value, Least), most = number(s.value, Most);
        s.time += dt;
        const bool round = s.time >= period;
        if (round) s.time = std::fmod(s.time, period);
        if (!flag(s.value, Random)) l.strength = least + (most - least) * (1 - std::fabs(2 * s.time / period - 1));
        else if (round) l.strength = lerp(least, most, random());
    }
    if (!s.busy) return;
    const int to = 1 - s.value;
    s.fade += dt;
    if (s.fade < number(to, FadeTime)) {
        if (!flag(s.value, Coloured)) return;
        const float t = s.fade / number(to, FadeTime);
        if (flag(to, Coloured))
            for (int a = 0; a < 3; ++a) l.color[a] = lerp(number(s.value, Red + a), number(to, Red + a), t);
        if (!flag(s.value, Flickers) && !flag(to, Flickers)) l.strength = lerp(number(s.value, Strength), number(to, Strength), t);
        return;
    }
    s.busy = false;
    s.time = 0;
    s.value = to;
    if (!flag(to, Flickers)) l.strength = number(to, Strength);
    if (flag(to, Coloured)) for (int a = 0; a < 3; ++a) l.color[a] = number(to, Red + a);
    else if (to == 0) std::copy_n(s.lampColor, 3, l.color);
    changed(object);
}
// "agen" {limited?, seconds}, "age2" {again and again?, longest pause}, "age3" {delay?, from, to}.
// Orig: EvilTwin.exe 0x00495860 (2), 0x00495A30 (3), 0x00495A70 (4), 0x00495640 (update)
void Logic::generatorAct(int object, int action) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (!s.active) return;
    const auto each = [&](auto f) { for (const int g : s.generators) f(g); };
    switch (action) {
        case 2: case 4:
            if (s.generators.empty()) { s.busy = s.ended = true; changed(object); return; }
            if (action == 2) s.time = 0;
            if (s.goal) {
                s.next = action;
                s.wait = lerp(o.f32(fourcc("age3"), 1), o.f32(fourcc("age3"), 2), random());
            } else {
                each([&](int g) { action == 2 ? particles.on(g) : particles.burst(g); });
            }
            break;
        case 3:
            s.next = 0;
            each([&](int g) { particles.off(g); });
            if (s.generators.empty() && s.busy) { s.busy = s.ended = false; changed(object); return; }
            break;
        case 5: case 6: each([&](int g) { particles.suspend(g, action == 5); }); break;
        case 7: case 8: s.goal = action == 7; break;
        default: return;
    }
    updateGenerator(object, 0);
}
void Logic::updateGenerator(int object, float dt) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (s.generators.empty()) return;
    const int g = s.generators[0];
    if (s.active && s.next && (s.wait -= dt) <= 0) {
        s.next == 2 ? particles.on(g) : particles.burst(g);
        s.next = 0;
    } else if (s.active && !s.next && o.u32(fourcc("age2"), 0) && (s.fade -= dt) <= 0) {
        particles.burst(g);
        s.fade = std::max(random() * o.f32(fourcc("age2"), 1), 0.01f);
    }
    if (s.active && s.busy && o.u32(fourcc("agen"), 0) && !particles[g].ending && (s.time += dt) >= o.f32(fourcc("agen"), 1)) particles.off(g);
    const bool on = particles[g].on, blowing = particles.blowing(g);
    if (on == s.busy && blowing == s.ended) return;
    s.busy = on;
    s.ended = blowing;
    changed(object);
}
// Sets off a copy of the second generator where a particle of the first one lands: splashes, sparks.
// Orig: EvilTwin.exe 0x0048D160
void Logic::updateSpawner(int object, float dt) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    for (State::Puff& p : s.puffs)
        if (p.left > 0 && (p.left -= dt) <= 0) particles.off(p.generator);
    const auto kind = o.data.find(fourcc("aggn"));
    if (!s.active || s.generators.size() < 2 || kind == o.data.end() || kind->second.size() < 5 || kind->second[4] > 1) return;
    const auto& father = particles[s.generators[0]];
    if (!father.struck) return;
    const Vec3 at = father.struckAt;
    auto puff = std::find_if(s.puffs.begin(), s.puffs.end(), [&](const State::Puff& p) { return !particles[p.generator].on; });
    if (puff == s.puffs.end()) {
        if (s.puffs.size() >= std::max(o.u32(fourcc("aggn"), 0), 1u)) return;
        s.puffs.push_back({particles.copy(s.generators[1]), 0});
        puff = s.puffs.end() - 1;
    }
    particles.place(puff->generator, at);
    if (particles[puff->generator].emitter->once) particles.burst(puff->generator);
    else particles.on(puff->generator);
    puff->left = kind->second[4] == 1 ? std::max(o.f32(fourcc("agg3"), 0), 0.1f) : 0;
}
float Logic::random() {
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return float(seed_ >> 8) / float(1 << 24);
}
// "asnd": how it repeats (0 not, 1 after a fixed time, 2 after about that time),
// those times, the time to fade in and out, and whether it starts by itself.
// All times are in tenths of a second. Orig: EvilTwin.exe 0x00440F70 (load),
// 0x00441450 (play), 0x004414F0 (stop), 0x004415A0, 0x00441610 (fade), 0x004416B0 (update)
void Logic::soundAct(int object, int action, std::uint32_t value) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (!s.active) return;
    if (o.type == Type::SoundGroup) {  // Orig: EvilTwin.exe 0x00440DB0, 0x00440E10
        const std::uint32_t entry = action == 2 || action == 6 ? value : std::uint32_t(action - (action < 6 ? 3 : 7));
        const std::uint32_t group = o.reference(fourcc("CGS\xC4"));
        if (action < 2 || action > 9 || entry >= o.u32(fourcc("agsd"), 0)) return;
        const auto now = groupVolumes_.find(group);
        s.volumeFrom = now == groupVolumes_.end() ? 1.0f : now->second;
        s.fade = o.f32(fourcc("agsd"), 1 + 2 * entry);
        s.wait = action < 6 ? 0.0f : o.f32(fourcc("agsd"), 2 + 2 * entry);
        s.time = 0;
        s.busy = true;
        return;
    }
    if (s.sounds.empty()) return;
    const std::size_t times = autoStart(o) - 2;
    const float in = o.f32(fourcc("asnd"), times) / 10, out = o.f32(fourcc("asnd"), times + 1) / 10;
    const bool multi = o.reference(kMultiSound) != 0;
    const auto play = [&] {
        s.busy = true;
        s.fading = 0;
        s.wait = 0;
        if (o.u32(fourcc("asnd"), 0) == 0) soundRequests.push_back({SoundRequest::Play, s.sounds[0]});  // else in updateSound
    };
    switch (action) {
        case 2:
            play();
            if (!multi) soundRequests.push_back({SoundRequest::Fade, s.sounds[0], 1});
            break;
        case 3:
            if (s.busy) soundRequests.push_back({SoundRequest::Stop, s.sounds[0]});
            s.busy = false;
            s.fading = 0;
            break;
        case 5: {
            const float left = s.fading < 0 && out > 0 ? (1 - s.fade / out) * in : in;
            if (!multi) play();
            s.fading = 1;
            s.fade = left;
            if (!multi) soundRequests.push_back({SoundRequest::Fade, s.sounds[0], in > 0 ? 1 - left / in : 1});
            break;
        }
        case 6:
            if (!s.busy) return;
            s.fade = s.fading > 0 && in > 0 ? (1 - s.fade / in) * out : out;
            s.fading = -1;
            break;
        default: return;
    }
    changed(object);
}
void Logic::updateSound(int object, float dt) {
    const LogicObject& o = data_.objects[std::size_t(object)];
    State& s = state_[std::size_t(object)];
    if (!s.active || !s.busy || s.sounds.empty()) return;
    const std::uint32_t mode = o.u32(fourcc("asnd"), 0);
    if (s.fading != 0 && !o.reference(kMultiSound)) {
        const float all = o.f32(fourcc("asnd"), autoStart(o) - (s.fading > 0 ? 2 : 1)) / 10;
        const bool in = s.fading > 0;
        s.fade -= dt;
        if (s.fade <= 0) { s.fade = 0; s.fading = 0; changed(object); }
        const float left = all > 0 ? s.fade / all : 0;
        soundRequests.push_back({SoundRequest::Fade, s.sounds[0], in ? 1 - left : left});
        if (!in && s.fading == 0) {
            soundRequests.push_back({SoundRequest::Stop, s.sounds[0]});
            s.busy = false;
            return;
        }
    }
    if (mode == 0) {
        if (soundPlaying) {
            if (soundPlaying(s.sounds[0])) return;
            for (const SoundRequest& r : soundRequests)  // about to begin
                if (r.kind == SoundRequest::Play && r.id == s.sounds[0]) return;
        }
        s.busy = false;
        changed(object);
    } else if ((s.wait -= dt) < 0) {
        soundRequests.push_back({SoundRequest::Play, s.sounds[0]});
        const float spread = mode == 2 ? o.f32(fourcc("asnd"), 2) : 0;
        s.wait = (o.f32(fourcc("asnd"), 1) + (random() - 0.5f) * spread) / 10;
    }
}
void Logic::collected(std::uint32_t uid) {
    for (std::size_t i = 0; i < state_.size(); ++i)
        if (data_.objects[i].uid == uid && data_.objects[i].type == Type::Bonus) {
            state_[i].value = 0;
            state_[i].ended = true;  // announced in the next step
        }
}
// Hero actions 22 and 23. Orig: EvilTwin.exe 0x004A46B0, 0x004A4710
Vec3 Logic::conveyor() const {
    if (conveyor_ < 0 || data_.objects[std::size_t(conveyor_)].type != Type::Conveyor) return {};
    const LogicObject& o = data_.objects[std::size_t(conveyor_)];
    const int way = state_[std::size_t(conveyor_)].value;
    if (way == 0) return {};
    const float u = o.f32(fourcc("awkw"), way == 2 ? 3 : 2), v = o.f32(fourcc("awkw"), way == 2 ? 5 : 4);
    const float speed = (std::fabs(u) > std::fabs(v) ? u : v) * o.f32(fourcc("awkw"), 6) * 100;
    return Vec3{o.f32(fourcc("awk3"), 0), o.f32(fourcc("awk3"), 1), o.f32(fourcc("awk3"), 2)} * speed;
}
bool Logic::fading() const {
    for (std::size_t i = 0; i < state_.size(); ++i)
        if (data_.objects[i].type == Type::BiState && data_.objects[i].external && state_[i].busy) return true;
    return false;
}
float Logic::fade() const {
    float f = 0;
    for (std::size_t i = 0; i < state_.size(); ++i) {
        const LogicObject& o = data_.objects[i];
        if (o.type != Type::BiState || !o.external) continue;
        const State& s = state_[i];
        if (opens(o)) { if (s.busy && !s.value) f = std::max(f, Iris::opening(s.time)); }
        else f = std::max(f, !s.busy ? float(s.value) : s.value ? Iris::opening(s.time) : Iris::closing(s.time));
    }
    return f;
}
bool Logic::drives(const original::Scene& scene, int node) const {
    for (; node >= 0; node = scene.nodes[std::size_t(node)].parent)
        if (std::size_t(node) < driven_.size() && driven_[std::size_t(node)]) return true;
    return false;
}

// Where the triggers in cines/movies/*.scn lead to, for a copy of the game without those files.
Logic::Transport afterFilm(int film) {
    switch (film) {
        case 0: return {0, 0, 0};              // the intro -> arrival
        case 1: return {2, 11, 0};             // the people's town -> the town hall
        case 2: case 3: return {9, 4, -1};     // (the first goes to the second and back)
        case 4: return {3, 1, 0};              // -> Joce
        case 5: return {9, 6, -1};
        case 6: return {4, 1, 4};              // -> the flying city
        case 7: return {4, 2, -1};             // the prism -> the boiler room of the storyteller
        case 8: return {9, 9, -1};
        case 9: return {4, 1, 3};              // found again -> the flying city
        case 10: return {6, 4, 0};             // -> Dave
        case 11: return {9, 12, -1};
        case 12: return {7, 3, 0};             // -> Loren Darith
        case 13: return {7, 0, 0};
        case 14: return {9, 16, -1};           // the end -> the credits
        case 15: return {5, 3, 5};             // the rainbow -> Stephos
        default: return {8, 0, -1};            // the main menu
    }
}
}  // namespace et
