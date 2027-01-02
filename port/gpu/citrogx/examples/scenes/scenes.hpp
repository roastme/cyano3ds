// Original scenes for the book, the tests and the examples. See each .cpp file.
#ifndef CITROGX_SCENES_SCENES_HPP
#define CITROGX_SCENES_SCENES_HPP

#include "kit.hpp"

namespace scenes {

// Colors of the paint box, bottom and top of each gradient.
enum Paint : unsigned {
    Violet,
    Ink,
    Red,
    Paper,
    Skin,
    Brass,
    Wood,
    DarkWood,
    Glass,
    Slate,
    Teal,
    Cloth,
    Tin,
    Dark,
    Glow,
    Trunk
};
const native::Image* figurePaint(); // The paint box of these colors.

// Mara, about 1.6 m tall, and Tolo, about 1 m tall. They look along +Z. Call finish() later.
// The second mesh holds the part that emits light.
void makeKeeper(Mesh& body, Mesh& lantern);
void makeRobot(Mesh& body, Mesh& pupil);
inline constexpr V3 kLantern{0.49f, 1.44f, 0.255f}; // The lantern in the space of the keeper.

// Violet Cay by day: an island with a lighthouse, a house, trees, a pier, a boat and two figures.
struct Island {
    // Draw any set of layers.
    enum Layer : unsigned {
        Sky = 1,
        Clouds = 2,
        Sea = 4,
        Foam = 8,
        Land = 16,
        Shadows = 32,
        Buildings = 64,
        Trees = 128,
        People = 256,
        Lights = 512,
        All = 1023
    };
    enum Time : unsigned { Day, Dusk, Night };

    bool make();       // Compute the shapes and textures. Call once after citrogx::start().
    void set(Time to); // Select the light. make() starts with the day.
    void draw(const Camera& camera, float seconds, unsigned layers = All) const;

    Time time = Day;
    Air air;
    std::uint32_t background = 0xFFE3CCFF; // Clear color in RGBA order.
    static Camera wide();                  // The whole island.
    static Camera close();                 // The two figures in front of the house.
    static Camera lamp();                  // The top of the lighthouse.
    static Camera shore();                 // Low over the water.
    static Camera above();                 // The house and its shadow.
    static Matrix keeperPlace();
    static Matrix robotPlace();

    const native::Look* water{}; // Replace the material of the sea to show one stage of it.
    bool joined = true;          // Close the gaps between the rings of the sea.
    bool outlines{};             // Cast the two figures with silhouettes. The others use marks.

    // Textures and shapes. The figure tools read them.
    const native::Image *ramp{}, *paint{}, *grass{}, *rock{}, *sand{}, *tower{}, *plaster{}, *leaves{},
        *cloud{}, *firstLines{}, *secondLines{}, *surf{};
    Mesh meadow, cliff, beach, towerBody, walls, crowns, things, lights, keeper, robot, surfBand,
        clouds, lantern, pupil, sky[3];
    std::vector<Mesh> shadows; // One closed block for each caster.
};

// The room of the keeper at night: a lamp, a stove and many corners.
struct Room {
    enum Layer : unsigned { Shell = 1, Furniture = 2, People = 4, Lights = 8, All = 15 };

    bool make();
    void draw(const Camera& camera, float seconds, unsigned layers = All) const;
    static Camera view();
    static Camera table(); // The lamp, the book and the cup.

    Air air;
    std::uint32_t background = 0x1B1847FF;
    const native::Image *ramp{}, *paint{}, *planks{}, *plaster{}, *rug{};
    Mesh floor, walls, carpet, things, keeper, robot, lamp, ember, window, lantern, pupil;
};

// A cave by the sea: a fire with hot air above it, crystals and dense mist.
struct Cave {
    enum Layer : unsigned {
        Rock = 1,
        Things = 2,
        People = 4,
        Lights = 8,
        Mist = 16,
        Haze = 32,
        All = 63
    };

    bool make();
    void draw(const Camera& camera, float seconds, unsigned layers = All) const;
    static Camera view();

    Air air;
    std::uint32_t background = 0x1B1847FF;
    const native::Image *ramp{}, *paint{}, *rock{}, *sand{}, *puff{};
    Mesh shell, ground, things, robot, pupil, coals, flames, crystals, outside;
    unsigned mistLayers = 64; // Quads of mist. The engine uses its small target from 48.
    bool mistTested{};        // Show the error of a depth test in the small target.
};

} // namespace scenes

#endif // CITROGX_SCENES_SCENES_HPP
