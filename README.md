<div align="center">

# ME1-NX

### BioWare's *Mass Effect* (Xbox 360), statically recompiled for the Nintendo Switch

</div>

> [!IMPORTANT]
> **We do not supply the game, and there is no download of it here.** This repository holds only the port's own code.
> Every file that comes from the game (its data, the code translated from its program, its converted shaders and the
> finished `me1.nro`) is made **on your own computer from your own legally obtained Xbox 360 copy** of *Mass Effect*.
> None may ever be added to this repository or attached to a release.

## Status

> [!WARNING]
> **In development: it has not run on a console yet.** The plan and what is done are in [docs/plan.md](docs/plan.md).

The third port of its family, after [DAO-NX](https://github.com/Chazq2023/DAO-NX) (*Dragon Age: Origins*) and
[DAO2-NX](https://github.com/Chazq2023/DAO2-NX) (*Dragon Age II*), whose renderer, runtime and build chain it uses: the
game's PowerPC program is translated to C++ and compiled for the Switch, and its Direct3D calls are drawn with deko3d.

The goal: a locked 30 fps (540p upscaled to 720p handheld, 720p upscaled to 1080p docked), both DLC packs (*Bring Down
the Sky* and *Pinnacle Station*), and the options menu on **L + R + −**.

## Contributing

Nothing made from the game may enter this repository. Turn on the checks that enforce it, once per clone:

```sh
git config core.hooksPath tools/hooks
```

## Credits and legal

The parts taken from other projects and their licences are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). ME1-NX
is an unofficial fan project, not affiliated with or endorsed by BioWare, Electronic Arts, Microsoft or Nintendo. *Mass
Effect* is a trademark of EA International (Studio and Publishing) Ltd. The port's own code is GPL-3.0
([LICENSE](LICENSE)).
