# Builds NewBliss.iso: a bootable CD image for x86 PCs (legacy BIOS) with a
# language model on it.
#
# Needs NASM (https://nasm.us) and Zig (https://ziglang.org), which is used
# as the C compiler and linker. Nothing else.
#
# Usage:  .\build.ps1 -Nasm C:\path\nasm.exe -Zig C:\path\zig.exe -Model C:\path\model.gguf
#         .\build.ps1 -Model C:\path\qwen.gguf -Model2 C:\path\smollm2.gguf ...   (two models on one CD)
#         .\build.ps1 -NoModel ...     (a small ISO; NewBliss then looks for a .gguf on your drives)
param(
    [string]$Nasm = "nasm",
    [string]$Zig = "zig",
    [string]$Model = "models\qwen2.5-0.5b-instruct-q8_0.gguf",
    [string]$Model2 = "",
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

# 3. Boot loader + kernel, then the CD image around them. The models go
#    after the first 1 MB of the image (sector 512), in their own file entries.
$boot = [IO.File]::ReadAllBytes("$PSScriptRoot/build/boot.bin")
$img = New-Object byte[] ($boot.Length + $padded.Length)
[Array]::Copy($boot, $img, $boot.Length)
[Array]::Copy($padded, 0, $img, $boot.Length, $padded.Length)
[IO.File]::WriteAllBytes("$PSScriptRoot/build/openhorizon.bin", $img)
$iso = Join-Path $OutDir "NewBliss.iso"
$isoArgs = @("-f", "bin", "-i", "build/")
$models = @(); $names = @()
if (-not $NoModel) {
    $models = @($Model); if ($Model2) { $models += $Model2 }
    $lba = 512
    for ($i = 0; $i -lt $models.Count; $i++) {
        $m = $models[$i]
        if (-not (Test-Path $m)) { throw "No model at $m. Put a Qwen or SmolLM2 .gguf there, pass -Model, or build with -NoModel." }
        $len = (Get-Item $m).Length
        if ($len -ge 4GB) { throw "A model must be smaller than 4 GB" }
        $def = if ($i) { "MODEL2" } else { "MODEL" }
        # named after the model, in 8.3 style: qwen2.5-0.5b-instruct-q8_0.gguf is QWEN2.GGUF on the CD
        $name = if ((Split-Path $m -Leaf) -match '^[A-Za-z][A-Za-z0-9]{0,7}') { $Matches[0].ToUpper() } else { $def }
        if ($names -contains $name) { $name = $def }
        $names += $name
        $isoArgs += @("-D${def}_SIZE=$len", "-D${def}_LBA=$lba", "-D${def}_NAME=$name")
        $lba += [math]::Ceiling($len / 2048)
    }
}
Invoke-Tool $Nasm ($isoArgs + @("boot/iso.asm", "-o", $iso)) "ISO"
if ($models.Count) {
    if ((Get-Item $iso).Length -ne 512 * 2048) { throw "The image before the model must be exactly 1 MB (the kernel grew too big?)" }
    $out = [IO.File]::Open((Resolve-Path $iso), [IO.FileMode]::Append)
    foreach ($m in $models) {
        $in = [IO.File]::OpenRead((Resolve-Path $m))
        $in.CopyTo($out, 4MB)
        $pad = (2048 - ($in.Length % 2048)) % 2048
        if ($pad) { $out.Write((New-Object byte[] $pad), 0, $pad) }
        $in.Close()
    }
    $out.Close()
}
Write-Host ("NewBliss.iso: kernel {0} KB ({1} sectors), checksum {2:X8}, models: {3}, image {4:N0} bytes" -f [math]::Round($kern.Length / 1024),
            $sectors, $sum, $(if ($models.Count) { ($models | ForEach-Object { "{0} ({1:N0} bytes)" -f (Split-Path $_ -Leaf), (Get-Item $_).Length }) -join ", " } else { "none" }), (Get-Item $iso).Length)
