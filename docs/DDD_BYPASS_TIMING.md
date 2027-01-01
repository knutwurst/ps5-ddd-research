# DDD pairing: the boot-time shutdown race

Empirical notes on a PS5 Slim (regular, non-Pro) on firmware 11.60 whose
detachable disc drive is stuck in `DELETE_INCOMPLETE`. These notes serve the
re-pairing goal, not a per-boot bypass.

## The pairing-state shutdown

On each boot the drive powers, spins, pulls in a disc, and the system shows a
full-screen pairing message with a single `OK` button. The drive keeps power
only while that message is on screen. Once the message is acknowledged or
cancelled, the unpaired-state logic calls `shutdownDdd()`, which powers the
drive off through `sceKernelIccDisableExtBDDriveOperation()`.

## The shutdown is irreversible until reboot

Once the drive enters the ICC shutdown state it ignores any power-on request. A
power-on API exists (`AM_PowerOnBdDrive`), but it has no effect on a drive that
already shut down. The bypass flags can only prevent a future shutdown, never
undo one that already happened. Recovery needs a reboot.

Source: Gl0ttis `ps5-ddd-bypass`, `docs/automounter/ddd-pairing.md`.

## Gl0ttis bypass test on 11.60

`Gl0ttis/ps5-ddd-bypass` v1.2.0 built from source with `ps5-payload-sdk` and
deployed over `elfldr` (port 9021).

The run was clean, with no crash:

```text
ps5-ddd-bypass v1.2.0
SceShellCore pid=58
firmware 11.60 detected

  shutdownDdd skip: OK
  pairing emulation: OK
  pairing cancel skip: OK
  emu status override: OK
  disc mount unblock: already set
  pairing completed: OK

bypass flags written OK

triggering disc mount...
  mount: DddRequestMount() = 0x80f40058
FAILED: drive was shut down before the bypass could prevent it
```

The payload set all six SceShellCore `.bss` flags correctly. The mount still
failed with `0x80F40058` because the drive had already shut down by the time the
payload ran. The flags were correct; they arrived too late.

## Why the WebKit Autoloader cannot hit the window

The bypass flags have to be set while the pairing message is still on screen and
the drive still holds power. The WebKit Autoloader (itsPLK, v0.9.0) launches
from the console browser, which needs UI interaction to reach. Dismissing the
pairing message to get there triggers the cancel path and powers the drive off.
By the time `elfldr` is up, the drive is already gone.

An early-boot entry closes this gap. `Gl0ttis/ps5-blu-point` jailbreaks over
DHCPv6 the moment the console boots with networking, with no console UI, so it
brings `elfldr` up while the pairing message is still on screen. This is why the
bypass lists Blu-Point as its prerequisite rather than a browser loader. Full
jailbreak is documented for 8.00 to 13.60, 11.60 included, over the same Relapse
kernel exploit.

## The bypass is not a fix

Every step here is RAM-only and reverts on reboot: the Gl0ttis flags, the
jailbreak, and the hypervisor-based disc patches alike. None of them re-pairs
the drive. They mask the unpaired state for one session and still need an
early-boot entry on every boot.

The persistent target is to move the drive out of `DELETE_INCOMPLETE` and
complete a real pairing that writes a valid paired record to ICC NVS. That is
unsolved so far: the state does not reduce to a single NVS byte, the NVS holds
no pairing keys, and the lever is the `/dev/ddd` ioctl path rather than a raw NVS
write. See [`NVS_WRITE_RESEARCH.md`](NVS_WRITE_RESEARCH.md) and
[`DDD_IOCTLS.md`](DDD_IOCTLS.md). The first step to probe is the DeleteForce
ioctl moving `DELETE_INCOMPLETE` (4) to `NOT_PAIRED` (2), then a fresh register
or pairing call issued while the drive still holds power.

## Operational note: kstuff-ng 1.06 beta

On 11.60 through the WebKit Autoloader 0.9.0, loading kstuff-ng 1.06 beta powers
the console off hard the moment kstuff loads. The older kstuff lite build is
stable. The beta assumes a newer chain than 11.60 provides. Keep a known-good
kstuff and do not update it to the newest beta.

## Environment

PS5 Slim (regular, non-Pro), firmware 11.60, Relapse kernel exploit plus kstuff
lite, `elfldr` on TCP 9021.
