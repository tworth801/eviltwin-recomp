#pragma once
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "game/hero_death.h"
#include "game/boss.h"
#include "game/character.h"
#include "game/combat.h"
#include "game/face.h"
#include "game/inventory.h"
#include "game/bolts.h"
#include "game/minigame.h"
#include "game/particles.h"
#include "original/animation.h"
#include "original/logic.h"
#include "original/scenario.h"
#include "original/scene.h"

namespace et {
// Values that outlive a level ("Scv" in Default.sce), by object and property.
class Persistent {
public:
    void set(std::uint32_t uid, int property, std::uint32_t value) { values_[{uid, property}] = value; }
    std::optional<std::uint32_t> get(std::uint32_t uid, int property) const;
    void newMission(const original::Scenario& s);  // forgets what belongs to one mission
    std::string text() const;                      // for the save file
    static Persistent parse(std::string_view text);
    bool empty() const { return values_.empty(); }

private:
    std::map<std::pair<std::uint32_t, int>, std::uint32_t> values_;
};

// What the hero does, for one step of the logic. Positions in cm.
struct LogicInput {
    Vec3 feet;
    bool dead = false;  // his death has been shown to its end
    bool alive = true, super = false, grounded = true, charging = false;
    bool hanging = false;  // by his hands, from an edge or a wall
    float speed = 0;       // m/s over the ground
    bool flying = false;   // he steers Steph's paper plane
    bool aiming = false;  // looks through his own eyes to shoot
    bool action = false;  // the button to use things was pressed
    bool fireLetGo = false;  // the button he shoots with was let go just now
    int pedal = -1;       // Pedals::step()
    bool stomping = false;  // Cyprien's jump attack
    float wave = 0;         // cm: how far the shock wave of SuperCyprien's super jump has come
    Vec3 waveAt;            // cm
    int points = 1;         // life those two take
    int standingOn = -1;  // node, or -1
    int rayAt = -1;          // the character of Logic::characters that SuperCyprien's death ray is on
    bool rayBeat = false;    // this step is one in which it hurts
    std::function<bool(int)> touches;  // does his body touch something at or below this node?
    // Shots that struck something in this step: a node, or a character of Logic::characters.
    struct Hit { int node; ShotKind kind; int character = -1; int points = 1; bool trap = false; };  // trap: by a root, not by a shot just now
    bool sheltered = false;  // inside a ball of Dave's
    std::vector<Hit> hits;
    const CollisionWorld* world = nullptr;  // without one the characters stand still
    const Inventory* inventory = nullptr;
    Vec3 look{0, 1, 0};           // the way he looks
    const Mat4* view = nullptr;   // where the camera of the game is: its axes and its place, cm
};
// The model of the hero, for the clips that films play with him.
struct HeroModel {
    const original::Scene* scene = nullptr;
    const std::vector<original::AnimationSet>* sets = nullptr;
    const std::map<std::uint32_t, std::uint32_t>* ids = nullptr;  // LogicData::ids of his file
    const std::vector<FacePlayer>* faces = nullptr;  // made while he looked as in his file
};

// Runs the rules of a level and the objects they act on.
// Orig: EvilTwin.exe 0x004136A0 (frame), 0x004B42F0 (a property changed), 0x004B5AD0 (rule)
class Logic {
public:
    // Does a rule wait for this shot at this node?
    bool claims(const original::Scene& scene, int node, ShotKind kind) const;
    struct Transport { int mission, level, entry; };  // entry -1: the first
    // Things for the game to do; the reader clears them.
    struct Events {
        std::optional<Transport> transport;
        std::optional<Vec3> teleport;  // cm
        std::optional<Vec3> look;      // and turned that way
        int damage = 0;                // health points
        int hitBy = 0;                 // the action that took them: 5, 6 a shock, 11, 12 a blow (from the front, from behind), 13 his head, 14 his body
        HeroDeath::Way die = HeroDeath::Way::None;
        float bounce = 0;              // thrown up by a net, cm/s
        std::optional<bool> super;     // becomes SuperCyprien, or himself again
        std::optional<bool> superOnly;  // stays SuperCyprien
        std::optional<bool> mayAim;              // through his eyes
        std::optional<bool> mayShoot;
        bool emptyHand = false;        // what he holds is put away
        bool stopPlane = false;        // the paper plane is let go of
        bool save = false;             // the photograph is taken; call saved() when that is done
        std::vector<std::pair<int, int>> items;  // type and amount, given or taken
        unsigned notes = 0;                      // of the notebook, one bit each
        std::vector<int> effects;                // on the hero: his actions 32-42, for HeroEffects
    };

    Logic() = default;
    // Takes the animations that the objects of the logic use out of `sets`.
    Logic(original::LogicData data, std::vector<original::AnimationSet>& sets, original::Scene& scene, const HeroModel& hero = {});
    // Everything as at the start of a level. `saved` and `scenario` may be null.
    void start(original::Scene& scene, const original::Scenario* scenario, const Persistent* saved);
    void restart(original::Scene& scene);  // he died
    void saved();                          // the screen for saving is closed: he may go on
    void step(original::Scene& scene, const LogicInput& in, float dt);
    void pose(original::Scene& scene, float alpha) const;  // between the last two steps; then updateWorld()
    void store(const original::Scenario& scenario, Persistent& out) const;

    Events events;
    // State for the game to read.
    bool heroActive() const { return heroActive_; }
    // The enemy that Joey's bubble lets the player roll about, or -1. Meanwhile Cyprien stands still.
    int ball() const { return ball_; }
    void rollBall(Vec3 way);
    void leaveBall();
    Vec3 planeWind() const { return planeWind_; }  // cm/s2, on Steph's plane
    Vec3 force() const { return force_; }      // cm/s2, on top of gravity
    Vec3 conveyor() const;                     // cm/s
    // Scenes of the story of which no film sets a view show that of their own camera (the credits).
    void useSceneCamera(const original::Scene& scene);
    int camera() const;                        // node of the camera of a scripted view, or -1
    float cameraFov() const;                   // of that view, as SceneNode::fov, or 0
    float shake() const { return shake_ + bossShake_; }     // cm that the camera is thrown up
    float fade() const;                        // how far the iris is closed: 1 is black
    int checkPoint() const { return checkPoint_; }  // node to come back at, or -1
    // Per node; hiding or disabling a node includes what hangs on it.
    std::vector<bool> visible, solid;
    std::vector<bool> shootable;  // shots strike it even where it is not solid
    std::vector<bool> unseen;     // the camera goes through it
    std::vector<float> opacity;

    // Can the logic move this node, or switch its collision, or react to touching it?
    bool drives(const original::Scene& scene, int node) const;
    bool moving() const { return moving_; }  // did any node move in the last step?

    std::vector<Character> characters;
    std::vector<std::unique_ptr<Boss>> bosses;
    Particles particles;  // points into the scene
    Particles screenParticles;  // on the screen, in front of the picture
    void showScreen(const original::Scene& s) { screen_ = &s; screenParticles = Particles(s); screenParticles.startAmbient(); }
    Bolts bolts;          // so does this
    std::vector<std::uint8_t> trailsOn;  // for Scene::trails
    bool isBoss(const original::Scene& scene, int node) const;
    bool isCharacter(const original::Scene& scene, int node) const;  // or a part of one, or of a boss

    // A bonus of the scene was picked up.
    void collected(std::uint32_t uid);
    // What to do with sounds; the reader clears it. Fade: `value` is the share of
    // its own volume. Group: the volume of all sounds of a group.
    struct SoundRequest { enum Kind { Play, Stop, Fade, Group } kind; std::uint32_t id; float value = 1; };
    std::vector<SoundRequest> soundRequests;
    // Is this sound (or multi-sound) still going? Without an answer sounds end at once.
    std::function<bool(std::uint32_t)> soundPlaying;
    std::vector<std::pair<std::uint32_t, bool>> bonusChanges;  // shown or hidden by a rule; the reader clears it

    // ---- Films (logic_film.cpp) ----
    // Says something by its key and tells how many seconds it takes; 0 if there is no such recording.
    std::function<float(const std::string& key, int speech)> say;  // `speech` is a new number each time
    std::function<void(int speech)> hush;                          // that one, or 0: all
    struct Line { std::string text; float seconds; };
    std::function<std::vector<Line>(const std::string& key)> written;  // the same as text
    // What is said now, or null. `voiced`: is it heard as well?
    const std::string* subtitle(bool* voiced = nullptr) const;
    bool filming() const { return !shows_.empty(); }
    void skipFilms();  // as the original does it: with what the film has ready for that
    // Of the hero while a film uses him.
    struct FilmedHero { bool moved = false, turned = false, hidden = false; Vec3 position, direction{0, 1, 0}; };
    std::optional<FilmedHero> filmedHero() const;  // nothing: no film
    std::vector<std::string> filmTrouble;  // events that were passed because nothing happened any more
    std::function<std::optional<original::LipRecord>(const std::string& key)> lips;  // how the mouth moves
    void poseFaces(original::Scene& scene) const;     // of the figures in the level
    void poseHeroFace(original::Scene& hero) const;
    // Heads that a film turns towards somebody, after everything else was posed. They leave `world` up to date.
    void turnHeads(original::Scene& scene, float dt);
    void turnHeroHead(original::Scene& hero, const Mat4& toLevel, const original::Scene& scene, float dt);  // toLevel: cm to cm
    FacePlayer* face(std::uint32_t uid);              // his too; null if absent
    bool poseHero(original::Scene& hero, float alpha) const;  // over his own animations; then updateWorld()
    // Nodes that hurt a boss when they are struck now, by the rules of the level and the state of the boss.
    std::vector<int> targets() const;
    // The ways out of the level ("TrgScenar"): where each is, cm.
    struct Exit { Vec3 at; int mission, level, zone; };  // cm; where it leads to, and its place in Scene::zones
    std::vector<Exit> exits(const original::Scene& scene, bool open = false) const;  // `open`: only those that work now
    // The sign that he reads: a key in "item_*.txt", or empty. The game stands still meanwhile.
    const std::string& sign() const { return sign_; }
    void closeSign();
    // Would the button to use things do something here?
    bool usable() const { return usable_; }
    // The contest that is going on, or null.
    const Contest* contest() const;

    const original::LogicData& data() const { return data_; }
    std::uint32_t property(int object, int index) const;  // raw 32 bits
    void setProperty(original::Scene& scene, int object, int index, std::uint32_t value);
    void act(original::Scene& scene, int object, int action, std::uint32_t value = 0, int source = -1);
    std::size_t rulesFired() const { return fired_; }

private:
    bool switched(int object) const;  // a rule turns this wind zone on
    struct State {
        bool active = true, busy = false, wanted = false, ended = false;
        int value = 0;           // the main property of the type
        int goal = 0, next = 0;  // N-State
        float time = 0;
        Vec3 phase;              // platform
        float turn = 0, axisPhase = 0, depth = 0, depthFrom = 0, depthTo = 0, sink = 0;
        int sinking = 0;         // 0 rest, 1 down, 2 up
        bool swinging = false;   // seesaw: `turn` in degrees, `depth` how far, `sink` where in the swing
        float phaseRate = 0;
        int node = -1, zone = -1;
        std::vector<int> nodes;  // check point; of a film: its announcements
        std::vector<int> clips;  // index in clips_, -1 for none
        std::vector<std::uint32_t> sounds;
        float fade = 0, wait = 0, volumeFrom = 1;  // sounds
        int fading = 0;          // 1 in, -1 out
        std::vector<int> generators;  // in `particles`
        int bolt = -1;                // in `bolts`
        int trail = -1;               // in Scene::trails
        struct Puff { int generator; float left; };
        std::vector<Puff> puffs;      // what a Spawner has set off
        int lamp = -1;                // in Scene::lamps
        float lampColor[3] = {};      // as in the file
    };
    struct Track {  // a set and the clip it plays
        original::AnimationSet set;
        original::AnimationBinding binding;
        int clip = -1;  // in clips_
        float frame = 0, previous = 0;
        float swept[2] = {0, 0};  // from and to in the last step
        bool wrapped = false;     // past the end and on from the start
        int segment = 0;
        int mixed = -1;  // in clips_: a second clip, blended in for `weight`
        float weight = 0, mixedFrame = 0;
        bool playing = false, posed = false;
        int moved = 0;  // steps until it rests
        bool hero = false;  // of his model instead of the level
        int idle = -1;      // in clips_: repeated from the start, if only films use this set
    };
    struct ClipRef { int track = -1; original::Clip clip; std::vector<int> parts; int segment = 0; bool ended = false; int extra = -1; };  // extra: the segment a film fills in itself
    struct Game { int object; Contest contest; int blend[2] = {-1, -1}; };
    struct Cellar {  // the monks' grapes. Orig: EvilTwin.exe 0x0045F5D0
        int object = -1, wine = -1, score = 0, needed = 3;
        struct Grape { int node = -1, clip = -1, state = 0; bool arrived = false; float rest = 0; } grapes[2];
        std::vector<int> crushers;
        float radius = 60, low = 0, high = 450, rise = 0.4f, level = 0;  // cm; the surface now
        bool go = false, won = false;
    };
    struct Platform { int object; Mat4 rest; Vec3 offset[2], turn[2]; };  // before and after the last step
    struct Detector { int detector, event, target; bool now = false, before = false; std::vector<int> rules; };

    void play(int clip, int segment = -1);
    void stop(int clip);
    void hold(int clip, bool atEnd);
    bool playing(int clip) const;
    bool ended(int clip) const;
    void advance(float dt);
    void movePlatform(Platform& p, float dt);
    void moveSeesaw(const original::Scene& scene, Platform& p, const LogicInput& in, float dt);
    void swingRope(int object, const LogicInput& in, float dt);
    void updateNet(const original::Scene& scene, int object, const LogicInput& in, float dt);
    void updateShake(int object, float dt);
    void soundAct(int object, int action, std::uint32_t value);
    void updateSound(int object, float dt);
    void generatorAct(int object, int action);
    void updateGenerator(int object, float dt);
    void updateSpawner(int object, float dt);
    void show(int clip, float share);  // of its length
    void turn(int clip, float fps);
    void mix(const int (&clips)[2], float value);
    void updateGame(Game& g, float dt);
    void updateCellar(original::Scene& scene, Cellar& c, const LogicInput& in, float dt);
    void updateLamp(original::Scene& scene, int object, float dt);
    void switchLamp(original::Scene& scene, int object, bool on);
    float random();

    void changed(int object, int property = -1);  // -1: whichever
    void queue(int rule);
    bool holds(const original::LogicRule& r) const;
    void update(original::Scene& scene, int object, const LogicInput& in, float dt);
    void detect(const original::Scene& scene, const LogicInput& in);
    void setBiState(int object, bool on);
    void setNState(int object, int state);
    bool inZone(const original::Scene& scene, int object, Vec3 feet) const;
    void subtree(const original::Scene& scene, int node, const std::function<void(std::size_t)>& f) const;
    std::uint32_t heroProperty(int index) const;
    bool fading() const;  // is the screen turning black, or back?

    original::LogicData data_;
    std::vector<State> state_;
    std::vector<Track> tracks_;
    std::vector<ClipRef> clips_;
    std::vector<std::vector<int>> watchers_;  // object -> rules with a condition on it
    std::vector<Detector> detectors_;
    std::vector<std::vector<int>> ruleDetectors_;  // per detection of a rule
    std::vector<int> queue_;
    std::vector<bool> queued_;
    std::vector<int> heroes_;
    std::vector<int> characterOf_;  // object -> index in characters, or -1
    struct Seen { bool active, joce; int life, state, milestone; bool operator==(const Seen&) const = default; };
    std::vector<Seen> seen_;        // of the characters, to notice what changes
    int heroPoints_ = 1;            // what his attack takes from who it hits
    void noticeCharacters();
    std::vector<int> bossOf_;       // object -> index in bosses, or -1
    std::vector<std::vector<std::uint32_t>> bossSeen_;  // their properties, to notice what changes
    Boss::World world(original::Scene& scene);
    void noticeBosses();
    std::vector<bool> solidAtStart_;
    const LogicInput* now_ = nullptr;  // during a step
    float dt_ = 0, bossShake_ = 0;
    bool detectCharacter(const original::Scene& scene, const LogicInput& in, const Detector& d) const;
    std::vector<bool> driven_;  // per node
    const original::Scene* screen_ = nullptr;
    std::vector<Platform> platforms_;
    std::vector<Game> games_;
    std::vector<Cellar> cellars_;
    struct Show;
    std::vector<std::shared_ptr<Show>> shows_;  // the films that play
    struct Rest { std::vector<Line> lines; float time, length; int speech; bool voiced; };
    std::vector<Rest> rests_;  // what is still being said when its film is over
    std::vector<int> begun_;                    // the films that began in this step
    std::map<std::uint32_t, int> filmClips_;    // by uid, in clips_
    std::map<std::uint32_t, std::uint32_t> heroIds_;
    std::vector<FacePlayer> faces_, heroFaces_;
    struct Gaze {  // Orig: the fields 0x44-0x74 of the "MMS\xC8" tool
        original::Film::Link head, at;
        int node = -1;
        bool hero = false, looking = false, started = false, watches = false;  // watches: not in a film, at Cyprien
        float speed = 5, limit = 0;
        Vec3 now;  // where the face points, in the space of what the head hangs on
        Mat4 posed = Mat4::identity(), turned = Mat4::identity();  // `local` by the animations, and as it was left
    };
    std::vector<Gaze> gazes_;
    Vec3 heroEyes_;  // cm in the level
    void watch(original::Scene& scene, int object, int action);
    std::map<std::uint32_t, Vec3> heroSpots_;  // by uid: parts of him that are looked at, cm in the level
    void gaze(original::Scene& scene, const original::Film::Tool& t, original::Film::Link at);
    static bool turnHead(Gaze& g, original::Scene& scene, std::optional<Vec3> at, float dt);  // false: done
    int sceneCamera_ = -1;                      // node
    float sceneFov_ = 0;
    int speeches_ = 0;  // how many lines were spoken in films
    int filmCamera_ = -1;                       // node
    float filmFov_ = 0;
    void startFilm(original::Scene& scene, int object, const original::Film& f, const LogicInput* in);
    void stopFilm(original::Scene& scene, int object);
    void abandon(Show& f);
    void toCheckPoint(const original::Scene& scene);  // where a rule wants him to go on after a film
    void updateFilms(original::Scene& scene, const LogicInput& in, float dt);
    void filmAct(original::Scene& scene, Show& f, const original::Film::Signal& a, const LogicInput* in);
    bool filmHolds(const Show& f, const original::Film::Signal& c) const;
    void endFilm(original::Scene& scene, Show& f, const LogicInput* in);
    void cutFilm(original::Scene& scene, Show& f, const LogicInput* in);
    void moveActor(original::Scene& scene, Show& f, std::size_t tool, const LogicInput& in, float dt);
    void poseFilms(original::Scene& scene) const;
    bool filmed(int node) const;                // does a film move the figure with this root?
    int nodeOf(const original::Scene& scene, original::Film::Link l) const;
    bool isHero(original::Film::Link l) const;
    bool skip_ = false;
    std::string sign_;
    std::vector<int> useRules_;  // that wait for the button
    struct Cue { int rule, target, boss, action; };
    std::vector<Cue> cues_;
    bool usable_ = false, askingUse_ = false, pressUsed_ = false;
    struct Hero { bool alive = true, dead = false, super = false, grounded = true, sheltered = false, changed = false, flying = false; float speed = 0; int held = -1; std::vector<int> counts; bool operator==(const Hero&) const = default; } hero_;
    bool heroActive_ = true, moving_ = false;
    float fallen_ = 0;  // how fast he last came down, cm/s
    float heroOff_ = 0, arriving_ = 0, shake_ = 0, heroSpeed_ = 0;  // cm; cm/s upwards
    std::optional<Vec3> heroAt_;
    Vec3 force_, planeWind_;
    int ball_ = -1;
    void endBall();
    int conveyor_ = -1, checkPoint_ = -1, camera_ = -1, afterFilm_ = -1;
    std::size_t fired_ = 0;
    std::uint32_t seed_ = 88172645u;
    std::map<std::uint32_t, float> groupVolumes_;
};

// Where the story goes on after a film, which is not shown.
Logic::Transport afterFilm(int film);
}  // namespace et
