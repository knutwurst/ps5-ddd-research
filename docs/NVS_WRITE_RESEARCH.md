# ICC NVS Write Research

Status as of 2026-11-01. Covers every public source found across GitHub,
GBAtemp, psx-place, PSDevWiki, ONE Jailbreak, general web search, plus
original binary analysis of SceSysCore.elf and SceShellCore.elf.

## Update 2026-12-28: cross-console evidence weakens the byte-write hypothesis

An independent researcher (dn3305, `ps4-ps5-disc-patch`, tested on FW 13.60)
published read-only ICC NVS dumps and a working disc-mount bypass. Three of
their findings bear on the plan below:

1. **Byte 0 at offset 0x1000 is not a reliable state indicator.** On their
   console it read `0x00` while the real SBL pairing state was `2`
   (`NOT_PAIRED`). Our `0x04`-at-state-4 match now looks like coincidence, not a
   clean enum field. Writing byte 0 to force `PAIRED` rests on an assumption the
   cross-console data contradicts.
2. **No pairing keys live in ICC NVS.** They read `/dev/iccnvs4`, `/dev/idata`
   (AACS/CPRM blobs) and `/system_data/sysreg` and found no usable host-key or
   auth material. Real drive authentication is an AACS `SEND KEY` exchange the
   drive itself rejects when unpaired, not a byte in NVS.
3. **The state moves through `/dev/ddd`, not through an NVS write.** Their
   console started in `DELETE_INCOMPLETE` (4) and reached `NOT_PAIRED` (2) by
   completing the pending delete with the DeleteForce ioctls
   (`0xC0284404/4405/4407`). See [`DDD_IOCTLS.md`](DDD_IOCTLS.md).

Net: the better-evidenced lever for the stuck `DELETE_INCOMPLETE` state is the
`/dev/ddd` ioctl path, not the raw byte write described below. The SysCore
`pwrite` precedent at `0xc30` is still real, but it updates the firmware/SDK
version record, which is not the pairing record. The protocol below stays here
for the record; treat the state-byte write as low-value and high-risk until the
record format is actually understood.

Over Discord (2026-12-28) the same researcher said neither the NVS write nor the
`/dev/ddd` delete is needed for their disc-mount result: their kernel patch
forces `GetPairingStatus` to report `PAIRED` in RAM and leaves the persistent
state untouched. Unverified here, but it points away from any persistent write.

## Has anyone written to ICC NVS on a PS5?

**No public payload or report.** But Sony's own SceSysCore binary does it.

### Public tools (all read-only)

| Project | What it does | Writes NVS? |
|---------|-------------|-------------|
| [earthonion/ddd_pair_dump](https://git.etawen.dev/earthonion/ddd_pair_dump) | Dumps the 4-stage SBL/SCSI pairing handshake (nonce, drive cert, register request, status) | No |
| [bc160201983/Troubleshoot-PS5-disc-drive-pairing](https://github.com/bc160201983/Troubleshoot-PS5-disc-drive-pairing) | Read-only diagnostic: `lstat()` + `GET_STATUS` ioctl | No |
| [manoma080/ddd_status](https://github.com/manoma080/ddd_status) | Shows pairing status of detachable disc drive | No |
| [StonedModder/ps5-beeper-LED-Controller](https://github.com/StonedModder/ps5-beeper-LED-Controller) | ICC kernel research: buzzer + LED control via `sceKernelIcc*` calls | No (controls beeper/LED, not NVS) |
| [Al-Azif/ps-disc-detect](https://github.com/Al-Azif/ps-disc-detect) | Issue #2 asks about pairing on jailbroken consoles | No answer given |

### Has anyone restored a ddd_pair_dump backup?

No. alexfree (GBAtemp, Jun 23 2026): "From what I've been told it's never
been tested if it restores correctly." The dump captures SBL handshake
artifacts, not the raw NVS record. Restoring it would require replaying
the SBL registration flow, not a simple byte write.

### PSDevWiki documented IOCTLs

The PS5 IOCTL page lists driveauth calls on `/dev/driveauth`:

- `_sceSblDriveauthSmSetPairingInfo` (ioctl `0xc028530c`)
- `_sceSblDriveauthSmSetHostKey` (ioctl `0xc028530d`)

No argument layout, behavior notes, or usage examples documented.
Nobody has reported calling these.

### Community consensus (Oct/Nov 2026)

ONE Jailbreak (Oct 2026): "There is currently no way to pair a disc drive
on a jailbroken PS5. [...] There is no public method to restore that
pairing offline yet."

The only confirmed recovery path is updating to the latest firmware and
completing online pairing via PSN. This removes jailbreak access on FW
14.00+.

---

## BREAKTHROUGH: Sony's SceSysCore writes to iccnvs4

### Discovery

Disassembly of `SceSysCore.elf` (FW 11.60) reveals that Sony's own debug
service (SceMdbg) writes to `/dev/iccnvs4` using raw `pwrite()`.

### The function (vaddr 0x4a820)

```
0x4a930: LEA rdi, "/dev/iccnvs4"
0x4a937: MOV esi, 0x10002          ; O_RDWR | flags
0x4a945: CALL open()
0x4a955: MOV edx, 0x8              ; count = 8 bytes
0x4a95a: MOV ecx, 0xc30            ; offset = 0xc30
0x4a963: CALL pread()              ; read 8 bytes from 0xc30
0x4a968: TEST eax, eax             ; check return
0x4a974: CMP [result], [expected]  ; compare with expected SDK version
0x4a97a: JE skip_write             ; skip if already correct
0x4a97c: LEA rdi, "mDBG: Write SDK Version"
0x4a983: CALL log()                ; log the write
0x4a98f: MOV edx, 0x8              ; count = 8 bytes
0x4a994: MOV ecx, 0xc30            ; offset = 0xc30
0x4a99b: CALL pwrite()             ; WRITE 8 bytes to 0xc30
```

### What this proves

1. **`/dev/iccnvs4` opens with O_RDWR.** The kernel driver accepts
   read-write access.
2. **`pwrite()` works on iccnvs4.** Sony uses it in production code.
3. **No MAC/checksum before write.** The function reads 8 bytes, compares
   them, and writes 8 bytes back. No HMAC computation, no integrity
   validation, no SBL call. Raw byte replacement.
4. **Offset 0xc30 is not integrity-protected** through the device-node
   interface. If it were, SysCore would need to compute and write a MAC.

### Exhaustive call analysis

SysCore contains exactly:
- **1 pwrite** call: 8 bytes to offset 0xc30 (SDK version update)
- **2 pread** calls: 8 bytes from offset 0xc30, and one bulk read of
  0xc000 bytes (48 KB, in an unrelated "spk" function)

No code in SysCore reads from or writes to offset 0x1000.

### ShellCore NVS access

ShellCore references `/dev/iccnvs2` (console serial/model) and
`/dev/icc_nvs` (global NVS access path), but NOT `/dev/iccnvs4`.
ShellCore has `pwrite`-related log strings (for device file creation,
SQLite, PS4 disc), but none are NVS-related.

The DDD pairing state at offset 0x1000 is managed exclusively through
SBL functions (`sceSblDddGetPairingStatus`, `sceSblDddCheckPairing*`),
which go through the kernel SBL interface, not through raw device I/O.

---

## Updated risk assessment: writing 0x04 to 0x00 at offset 0x1000

### What changed

The SysCore discovery eliminates two risks from the previous assessment:

| Risk | Old assessment | New assessment |
|------|---------------|----------------|
| Kernel driver rejects pwrite | Unknown | **Eliminated.** Driver accepts writes at 0xc30; same driver serves 0x1000 |
| Flash write mechanism | Unknown | **Low risk.** Sony uses pwrite() in production; the driver handles flash correctly |

### Remaining risks

**1. MAC/checksum on the 0x1000 record (likelihood: UNKNOWN, reduced)**

The 0xc30 area has no MAC. But 0xc30 and 0x1000 are different records
with different purposes. The 0xc30 area stores SDK/factory info. The
0x1000 area stores DDD pairing state and possibly key material.

Arguments AGAINST a MAC at 0x1000:
- The 0xc30 area (same device, same flash) has no MAC
- The 4 bytes at 0x1000+0x10 are large (non-zero) values more consistent
  with key material than a 4-byte MAC
- SBL functions validate SERVER responses, not NVS records

Arguments FOR a MAC at 0x1000:
- The 0x1000 area is security-sensitive (pairing keys)
- SBL could add integrity protection that the device-node API bypasses
- The ICC firmware is independent and could validate records

**2. ICC firmware cross-validation (likelihood: medium)**

The ICC reads both areas independently. If it cross-checks 0xc30
(state 5 = FACTORY_PAIRED) against 0x1000 (changed to state 0 = PAIRED),
the mismatch could cause problems. The 0xc30 area would still say
FACTORY_PAIRED while 0x1000 says PAIRED.

**3. Inconsistent state (likelihood: certain, impact: unknown)**

Changing only byte 0 at 0x1000 from 0x04 to 0x00 produces a record
that says PAIRED, but the surrounding fields (bytes 0x01-0x2F) still
contain the DELETE_INCOMPLETE context. If the pairing flow wrote
different values to those fields for state 0 vs state 4, the record
is structurally invalid even without a MAC.

**4. Reversibility (positive change)**

Since pwrite() works, the original byte can be written back. A backup
of the entire 0x1000 record before modification makes the change
reversible, assuming no downstream process alters other areas in response
to the state change.

### Safe experiment protocol

1. `pread(fd, backup_buf, 0x40, 0x1000)` — back up 64 bytes
2. `pread(fd, backup_c30, 0x10, 0xc30)` — back up 16 bytes
3. Save both buffers to USB
4. **Write-test on 0xc30:** Write the SAME 8 bytes back (identity write).
   Verify by re-reading. This tests the pwrite pathway without changing
   any data.
5. **State byte write:** `pwrite(fd, "\x00", 1, 0x1000)` — change state
   from 0x04 to 0x00
6. Reboot and observe ICC behavior
7. If drive does not power on: write back 0x04 and reboot

### Bottom line

The SysCore pwrite discovery makes this approach significantly more
credible than it looked before the binary analysis. The kernel driver
accepts writes, no MAC is needed at 0xc30, and the mechanism is proven
by Sony's own code. The biggest remaining unknown is whether the 0x1000
record has its own integrity protection or whether the ICC firmware
cross-validates the two areas. Nobody has tested this.

The safe experiment protocol above minimizes risk: step 4 (identity
write) confirms the write pathway works without changing any state, and
step 7 provides a rollback path.
