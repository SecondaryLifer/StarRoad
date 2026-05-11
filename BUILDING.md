# Building

## Prerequisites

### 1. devkitPro toolchain (for the 3DS cross-compile)

**Arch / CachyOS:**
```bash
curl https://apt.devkitpro.org/install-devkitpro-pacman | sudo bash
sudo dkp-pacman -S 3ds-dev
```

Then add to your shell rc (`~/.bashrc`, `~/.config/fish/config.fish`, etc.):
```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
export PATH=$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH
```

**Other platforms:** see https://devkitpro.org/wiki/Getting_Started

Verify with: `arm-none-eabi-gcc --version`

### 2. Python 3 + pytest (for host-side tooling)

```bash
python3 -m venv .venv
source .venv/bin/activate     # bash/zsh
# or:   source .venv/bin/activate.fish     # fish
pip install -r tools/requirements.txt
```

### 3. Your own ROM dump

Place your legally-dumped USA ROM at `user/smrpg.sfc`. The build verifies it by SHA-256:
```
740646f3535bfb365ca44e70d46ab433467b142bd84010393070bd0b141af853
```

This matches the No-Intro `Super Mario RPG - Legend of the Seven Stars (USA)` release (32 Mbit, no copier header).

## Building

```bash
# Pull the disassembly submodule if you cloned without --recurse-submodules
git submodule update --init --recursive

# Activate the Python venv (see above), then:
make                # full build (assets + transpile + 3dsx)
make assets         # re-extract assets only
make transpile      # regenerate C from disassembly only
make clean          # remove build artifacts
```

The output `SuperMarioRPG.3dsx` runs in [Azahar](https://github.com/azahar-emu/azahar), [Lime3DS](https://github.com/Lime3DS), or on a real 3DS via the Homebrew Launcher.

## Testing the Python tooling

```bash
source .venv/bin/activate
pytest tools/tests/ -v
```
