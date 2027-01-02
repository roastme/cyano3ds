# Origin and other parts

## The renderer

EstebanPdN developed the renderer for ports of games to the Nintendo 3DS. The native draw calls came from the Twilight Princess port. The Wind Waker port introduced the interface. The Skyward Sword port then used it. CitroGX 1.0 started from the [renderer of that port](https://github.com/EstebanPdN/skyward-sword-3d/tree/8b5ee3c121bf44e503df060b20cad5801f7af357), without the game, the GX layer and the disc tools.

Bloom, the corner shade, the software PICA200, the examples and the book are new in CitroGX. The software PICA200 contains no code of an emulator.

## Tools and libraries

| Part | Use | In this repository |
| --- | --- | --- |
| [libctru](https://github.com/devkitPro/libctru) | Memory, threads and the services of the console | No. The programs link it. `host/3ds.h` declares the functions that the engine calls. |
| [devkitARM](https://devkitpro.org/wiki/Getting_Started) | Compiler and runtime | No |
| [picasso](https://github.com/devkitPro/picasso) | Assembler for the vertex programs | No |
| [3dstools](https://github.com/devkitPro/3dstools) | The `.3dsx` files | No |
| The packages in [requirements.txt](docs/book/requirements.txt) | The PDF of the book | No |

## Fonts of the book

| Font | License |
| --- | --- |
| [Inter](https://github.com/rsms/inter) | [SIL Open Font License 1.1](docs/book/fonts/Inter-LICENSE.txt) |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) | [SIL Open Font License 1.1](docs/book/fonts/JetBrainsMono-LICENSE.txt) |
| [STIX Two Math](https://github.com/stipub/stixfonts) | [SIL Open Font License 1.1](docs/book/fonts/STIXTwoMath-LICENSE.txt) |

## Pictures

The CitroGX logo is from EstebanPdN. The examples generate their own shapes and textures. They load no game data.

The book and the README show frames from *The Legend of Zelda: Twilight Princess* and *The Legend of Zelda: The Wind Waker*. These games belong to Nintendo. The pictures show how a method operates, and the repository contains no file of the games. Nintendo has no part in this project.

The [MIT license](LICENSE) applies to the code, the text, the diagrams and the scenes of CitroGX. It does not apply to the pictures of the two games, and the parts in the tables keep their own licenses.
