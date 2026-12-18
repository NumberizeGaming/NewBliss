# Builds NewBliss.iso: a bootable CD image for x86 PCs (legacy BIOS) with a
# language model on it.
#
# Needs NASM (https://nasm.us) and Zig (https://ziglang.org), which is used
# as the C compiler and linker. Nothing else.
#
# Usage:  .\build.ps1 -Nasm C:\path\nasm.exe -Zig C:\path\zig.exe -Model C:\path\model.gguf
#         .\build.ps1 -NoModel ...     (a small ISO; NewBliss then looks for a .gguf on your drives)
param(
    [string]$Nasm = "nasm",
    [string]$Zig = "zig",
    [string]$Model = "models\qwen2.5-0.5b-instruct-q8_0.gguf",
    [switch]$NoModel,
    [string]$OutDir = "."
)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build | Out-Null

function Invoke-Tool([string]$exe, [string[]]$toolArgs, [string]$what) {
    $ErrorActionPreference = "Continue"
    & $exe @toolArgs 2>&1 | ForEach-Object { Write-Host "$_" }
    if ($LASTEXITCODE -ne 0) { throw "$what failed" }
}

# 1. The kernel: kernel/ (the openHorizon core) and shell/ (console, shell,
#    startup and the chat), compiled for 32-bit x86 with no operating system
#    underneath. The chat (shell/bliss.c, with llm/qwen.c) uses SSE2 for
#    speed; everything else is plain i686, so interrupt handlers never touch
#    the SSE registers.
$common = @("-target", "x86-freestanding-none", "-ffreestanding", "-fno-stack-protector", "-fno-pic", "-O2", "-Wall",
            "-Wno-unused-function", "-fno-sanitize=all", "-Ikernel", "-Ishell", "-Illm", "-c")
Invoke-Tool $Nasm @("-f", "bin", "kernel/bios16.asm", "-o", "build/bios16.bin") "bios16.asm"
Invoke-Tool $Nasm @("-f", "elf32", "-i", "build/", "kernel/entry.asm", "-o", "build/entry.o") "entry.asm"
$objs = @("build/entry.o")
foreach ($src in @(Get-ChildItem kernel/*.c) + @(Get-ChildItem shell/*.c)) {
    $obj = "build/" + $src.BaseName + ".o"
    $cpu = if ($src.BaseName -eq "bliss") { @("-mcpu=pentium4", "-mfpmath=sse") } else { @("-mcpu=i686") }
    Invoke-Tool $Zig (@("cc") + $common + $cpu + @($src.FullName, "-o", $obj)) $src.Name
    $objs += $obj
}
Invoke-Tool $Zig (@("cc", "-target", "x86-freestanding-none", "-mcpu=i686", "-nostdlib", "-static",
                    "-T", "kernel/link.ld", "-Wl,--build-id=none", "-o", "build/kernel.elf") + $objs) "link"
Invoke-Tool $Zig @("objcopy", "-O", "binary", "build/kernel.elf", "build/kernel.raw") "objcopy"

# 2. The boot loader, told how many CD sectors the kernel takes and its
#    checksum (the dword sum), so it can check the copy it loads.
$kern = [IO.File]::ReadAllBytes("$PSScriptRoot/build/kernel.raw")
$sectors = [math]::Ceiling($kern.Length / 2048)
$padded = New-Object byte[] ($sectors * 2048)
[Array]::Copy($kern, $padded, $kern.Length)
[uint64]$sum = 0
for ($i = 0; $i -lt $padded.Length; $i += 4) { $sum += [BitConverter]::ToUInt32($padded, $i) }
$sum = [uint32]($sum % 4294967296)
Invoke-Tool $Nasm @("-f", "bin", "-DBOOT_LBA=24", "-DKERNEL_SECTORS=$sectors", ("-DKERNEL_SUM=0x{0:X8}" -f $sum),
                    "boot/boot.asm", "-o", "build/boot.bin") "boot loader"

# 3. Boot loader + kernel, then the CD image around them. The model goes
#    after the first 1 MB of the image (sector 512), in its own file entry.
$boot = [IO.File]::ReadAllBytes("$PSScriptRoot/build/boot.bin")
$img = New-Object byte[] ($boot.Length + $padded.Length)
[Array]::Copy($boot, $img, $boot.Length)
[Array]::Copy($padded, 0, $img, $boot.Length, $padded.Length)
[IO.File]::WriteAllBytes("$PSScriptRoot/build/openhorizon.bin", $img)
$iso = Join-Path $OutDir "NewBliss.iso"
$isoArgs = @("-f", "bin", "-i", "build/")
$modelLen = 0
if (-not $NoModel) {
    if (-not (Test-Path $Model)) { throw "No model at $Model. Put a Qwen .gguf there, pass -Model, or build with -NoModel." }
    $modelLen = (Get-Item $Model).Length
    if ($modelLen -ge 4GB) { throw "The model must be smaller than 4 GB" }
    $isoArgs += @("-DMODEL_SIZE=$modelLen", "-DMODEL_LBA=512")
}
Invoke-Tool $Nasm ($isoArgs + @("boot/iso.asm", "-o", $iso)) "ISO"
if ($modelLen) {
    if ((Get-Item $iso).Length -ne 512 * 2048) { throw "The image before the model must be exactly 1 MB (the kernel grew too big?)" }
    $out = [IO.File]::Open((Resolve-Path $iso), [IO.FileMode]::Append)
    $in = [IO.File]::OpenRead((Resolve-Path $Model))
    $in.CopyTo($out, 4MB)
    $pad = (2048 - ($modelLen % 2048)) % 2048
    if ($pad) { $out.Write((New-Object byte[] $pad), 0, $pad) }
    $in.Close(); $out.Close()
}
Write-Host ("NewBliss.iso: kernel {0} KB ({1} sectors), checksum {2:X8}, model {3}, image {4:N0} bytes" -f [math]::Round($kern.Length / 1024),
            $sectors, $sum, $(if ($modelLen) { "{0:N0} bytes" -f $modelLen } else { "none" }), (Get-Item $iso).Length)
