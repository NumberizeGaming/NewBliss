# NewBliss

**An operating system for running LLMs. The first [openHorizon](https://github.com/NumberizeGaming/openHorizon) distro.**

NewBliss boots straight into a language model. No Windows, no Linux, no Python, no drivers to install: put the CD in, wait for the model to load, and chat with it. The model runs on the processor, inside NewBliss's own kernel, with its own code to read `.gguf` files and run them.

![NewBliss starting up](screenshots/boot.png)

## What's in it

- **Everything from openHorizon:** the boot loader, the 32-bit kernel, BIOS drives (hard disks, CDs, USB sticks), FAT12/16/32 read and write, ISO 9660, a RAM disk, and the shell with history and Tab completion.
- **A language model runner** (`llm/qwen.c`), written from scratch:
  - Reads Qwen and SmolLM2 models in GGUF format, with Q8_0 or Q4_0 weights.
  - Runs them with SSE2.
  - Has its own tokenizer and chat template for each kind.
- **The chat:** type a message and the model answers, word by word. Esc stops a reply.
- **More than one model:** put Qwen and SmolLM2 on the same CD, and `/models 2` switches between them.
- **Its own look:** night purple, with a purple-to-pink logo.

## Talking to it

At the `R:\>` prompt, type `chat`. NewBliss finds a model, loads it with a progress bar, and you can start typing.

![Chatting with Qwen in NewBliss](screenshots/chat.png)

![Switching from Qwen to SmolLM2 in NewBliss](screenshots/smollm2.png)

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

**Tested models:**

| Model | File | Size | Made by |
|---|---|---|---|
| Qwen2.5 0.5B Instruct | `qwen2.5-0.5b-instruct-q8_0.gguf` from [Qwen](https://huggingface.co/Qwen/Qwen2.5-0.5B-Instruct-GGUF) | 644 MB | Alibaba Cloud's Qwen team |
| SmolLM2 360M Instruct | `smollm2-360m-instruct-q8_0.gguf` from [HuggingFaceTB](https://huggingface.co/HuggingFaceTB/SmolLM2-360M-Instruct-GGUF) | 369 MB | Hugging Face |

Both are under the Apache 2.0 license. Other Qwen2, Qwen2.5 and SmolLM2 models in Q8_0 or Q4_0 should work, as long as they fit in memory. SmolLM2 is a Llama-type model, but other Llama-type models don't work yet: they split text into words differently.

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

For a CD with both models (about 1 GB), add `-Model2 C:\path\to\smollm2-360m-instruct-q8_0.gguf`. NewBliss starts with the first one; type `/models 2` in the chat to switch.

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
  qwen.c      the model runner: GGUF, the tokenizers, Qwen and SmolLM2
build.ps1     the build
```

`llm/qwen.c` doesn't depend on NewBliss. The same file runs QwenRunner, the HorizonOS app in the [HorizonOS Application Store](https://github.com/NumberizeGaming/HorizonOS-AppStore).

## Related

- [openHorizon](https://github.com/NumberizeGaming/openHorizon): the open-source base NewBliss is built on.
- [HorizonOS](https://github.com/NumberizeGaming/HorizonOS): the full desktop operating system.

## License

MIT. See [LICENSE](LICENSE). The models are not part of this repository and have their own licenses (Apache 2.0).
