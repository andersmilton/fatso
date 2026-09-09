# fatso manual Workbench test checklist

Use this after installing the latest `build/fatso` as `L:fatso` and installing the DOSDriver as `DEVS:DOSDrivers/FAT0` or equivalent.

Use a disposable test volume: this checklist creates, renames, and deletes files and changes the volume label. For a read-only first check, see [Testing and diagnostics](../docs/testing.md#first-check).

## Setup

- [ ] Copy latest handler:

  ```text
  Copy build/fatso L:fatso
  ```

- [ ] Confirm the DOSDriver uses the expected settings:

  ```text
  FileSystem = L:fatso
  DosType = 0x4d534400
  Activate = 1
  ```

- [ ] Reboot, or otherwise ensure the old handler instance is not still running.

## 1. ACTIVATE=1 startup volume icon

Expected:

- Workbench starts without freezing.
- The FAT volume icon appears without first opening `FAT0:` from Shell.
- The icon is a normal disk/volume icon, not a gray placeholder/project icon.
- The label is the FAT volume label, not `FAT0:MSD\0` or another corrupted label.

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## 2. Open volume from Workbench

Action:

- Double-click the volume icon.

Expected:

- The drawer window opens.
- No requester says `The icon(s) have no default tool(s).`
- Workbench remains responsive.
- Directory contents look correct.
- Accented filenames, if present, display correctly according to the current Latin-1-ish/CP850 policy.

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## 3. Workbench file/drawer operations

Action:

- Create a new drawer on the FAT volume from Workbench, if your Workbench setup exposes that menu item.
- Rename the drawer.
- Delete the drawer.
- Optionally copy a small file onto the volume, rename it, and delete it.

Expected:

- Create succeeds.
- Rename succeeds.
- Delete succeeds.
- The window updates normally.
- No stale ghost entries remain after reopening the window.

Result:

- [ ] PASS
- [ ] FAIL
- [ ] SKIPPED

Notes:

```text

```

## 4. Workbench disk Rename...

Action:

- Select the FAT volume icon.
- Use Workbench `Rename...`.
- Enter a new simple label, for example:

  ```text
  FATSO95
  ```

Expected:

- `Rename...` is enabled/clickable.
- Rename succeeds without freezing.
- The disk icon label updates immediately.
- If the volume window was open, it remains open and retitles normally.
- Shell access through `FAT0:` still works after the visible volume label changes.

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## 5. Workbench Show All Files

Action:

- Keep the FAT volume window open.
- Toggle Workbench `Show All Files` for that window.

Expected:

- The setting changes normally.
- The volume window remains open.
- Workbench remains responsive and the directory contents refresh correctly.

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## 6. Volume label persistence

Action:

- Reboot or remount cleanly after the Workbench disk rename.

Expected:

- The volume icon appears with the renamed label.
- It does not revert to `FAT0` unless the FAT label was explicitly changed back.
- No placeholder `FAT0:MSD\0` icon appears.

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## 7. Shell sanity after Workbench operations

Action:

Run:

```text
fatso-fstest <volume>:FS_TEST
```

Expected:

- `ALL TESTS PASSED`
- SameLock warnings are acceptable if they look like:

  ```text
  WARN SameLock() returned 1, direct ACTION_SAME_LOCK returned 0
  ```

Result:

- [ ] PASS
- [ ] FAIL

Notes:

```text

```

## Summary

Overall result:

- [ ] PASS
- [ ] FAIL

Environment:

```text
AmigaOS/Workbench version:
Emulator/hardware:
Device/unit:
DOSDriver filename:
Volume label before test:
Volume label after test:
```
