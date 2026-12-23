# NewBliss

> ⚠️ **Version 1.1 has not been tested very much and might not work.** It has mostly been run in a virtual machine.

**An operating system for running LLMs. The first [openHorizon](https://github.com/NumberizeGaming/openHorizon) distro.**

NewBliss boots straight into a language model. No Windows, no Linux, no Python, no drivers to install: put the CD in, wait for the model to load, and chat with it. The model runs on the processor, inside NewBliss's own kernel, with its own code to read `.gguf` files and run Qwen.

![NewBliss starting up](screenshots/boot.png)

## What's in it

- **Everything from openHorizon:** the boot loader, the 32-bit kernel, BIOS drives (hard disks, CDs, USB sticks), FAT12/16/32 read and write, ISO 9660, a RAM disk, and the shell with history and Tab completion.
- **A language model runner** (`llm/qwen.c`), written from scratch:
  - Reads Qwen2, Qwen2.5, Qwen3, SmolLM2, Llama 3 and Gemma 3 models in GGUF format, including Q4_K_M, Q8_0 and Q4_0 files.
  - Runs them with SSE2.
  - Has its own tokenizers (BPE and SentencePiece) and chat templates.
- **The chat:** type a message and the model answers, word by word. Esc stops a reply.
- **Its own look:** night purple, with a purple-to-pink logo.

## Talking to it

At the `R:\>` prompt, type `chat`. NewBliss finds a model, loads it with a progress bar, and you can start typing.

![Chatting with Qwen in NewBliss](screenshots/chat.png)

In the chat, commands start with `/`:

| Command | What it does |
|---|---|
| `/help` | Show the chat commands |
| `/new` | Start a new chat (the model forgets the last one) |
| `/temp 0.7` | How adventurous the replies are, from 0 to 1.5. 0 gives the same reply every time |
| `/info` | Which model, its size, and how much of its memory this chat uses |
| `/models` | The models NewBliss can see. `/models 2` switches to the second |
| `/clear` | Clear the screen |
| `/exit` | Back to the shell. `chat` brings you back |

## The shell commands

| Command | What it does |
|---|---|
| `chat` | Talk with the language model |
| `models` | The language models on this PC. `models 2` loads the second |
| `sysinfo` | This computer at a glance, with the logo (also `neofetch`) |
| `logo` | The NewBliss logo |
| `help` | Show the commands |
| `cls` | Clear the screen |
| `ver`, `date`, `time`, `mem` | Version, date, time, memory |
| `drives` | Drives with letters and free space |
| `dir`, `cd`, `type`, `write` | Look around and read or make files |
| `mkdir`, `del`, `copy`, `move` | Make, delete, copy and move files and folders |
| `reboot`, `shutdown` | Restart or turn off |

## Where the model comes from

NewBliss looks for `.gguf` files in this order:

1. The NewBliss CD (the normal ISO has Qwen2.5 0.5B Instruct, Q8_0, on it).
2. The top of each drive, and a folder called `Models` on it.
3. The RAM disk.

## Which models work

| Family | Tested with | Licence of the model |
|---|---|---|
| Qwen2, Qwen2.5 | `qwen2.5-0.5b-instruct-q8_0.gguf` | Apache 2.0 |
| SmolLM2 | `smollm2-360m-instruct-q8_0.gguf` | Apache 2.0 |
| Gemma 3 | `gemma-3-270m-it-Q8_0.gguf` | Google's Gemma terms |
| Qwen3, Llama 3 | not tested yet | each model's own |

Q4_K_M, Q8_0, Q4_0, F16 and F32 files work (tested: Q4_K_M with `qwen2.5-0.5b-instruct-q4_k_m.gguf`). Q5_K_M and Q6_K should work but are not tested; Q2_K and Q3_K files are not read. Q4_K_M files are smaller than Q8_0 but slower to answer here. The model has to fit in memory. Very small models often get facts wrong.


## Try it

You need:
- an x86 PC or virtual machine with legacy BIOS boot (not UEFI);
- a processor with SSE2;
- at least 16 MB of memory to start, and 1 GB to chat with the 0.5B model.

Then boot `NewBliss.iso`:

- **QEMU:** `qemu-system-i386 -cdrom NewBliss.iso -m 1536`. With KVM or WHPX it is much faster: add `-accel whpx` on Windows or `-accel kvm` on Linux.
- **VirtualBox or VMware:** make an "Other" 32-bit virtual machine with 1.5 GB of memory, and attach the ISO as its CD.
- **A real PC:** write the ISO to a USB stick and boot from it, with legacy boot (CSM) on.

Replies come at a few words a second on a modern PC, and slower in an emulator without acceleration.

## Build it

You need [NASM](https://nasm.us) and [Zig](https://ziglang.org), which is used as the C compiler and linker. Then, in PowerShell:

```powershell
.\build.ps1 -Nasm C:\path\to\nasm.exe -Zig C:\path\to\zig.exe -Model C:\path\to\qwen2.5-0.5b-instruct-q8_0.gguf
```

The result is `NewBliss.iso`, with the model inside it (about 650 MB).

To build a small ISO without a model, use `-NoModel`. NewBliss then looks for a `.gguf` on your drives.

## How it's laid out

```
boot/     the boot loader and the CD image builder (from openHorizon)
kernel/   the openHorizon kernel: interrupts, memory, drives, FAT
shell/
  startup.c   kmain() and the startup log
  console.c   the text screen and line editor
  shell.c     the commands
  look.c      NewBliss's colours and logo
  bliss.c     the chat: finds the model, loads it and talks with it
llm/
  qwen.c      the model runner: GGUF, the tokenizer and Qwen2
build.ps1     the build
```

`llm/qwen.c` doesn't depend on NewBliss. The same file runs QwenRunner, the HorizonOS app in the [HorizonOS Application Store](https://github.com/NumberizeGaming/HorizonOS-AppStore).

## Related

- [openHorizon](https://github.com/NumberizeGaming/openHorizon): the open-source base NewBliss is built on.
- [HorizonOS](https://github.com/NumberizeGaming/HorizonOS): the full desktop operating system.

## License

MIT. See [LICENSE](LICENSE). The Qwen model is not part of this repository and has its own license (Apache 2.0).
