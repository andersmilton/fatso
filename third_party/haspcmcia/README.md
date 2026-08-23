# HasPCMCIA 1.0

Fatso pins the 68000-compatible HasPCMCIA 1.0 binary from:

```text
ssh://git@git.uhc.fyi:64738/UHC/haspcmcia.git
commit 1f894bae97714aa405b7d1b49dc0eb366c2c2714
```

HasPCMCIA reports whether AmigaOS exposes `card.resource`. The combined Fatso
Installer uses its return code to select `compactflash.device` by default on
A600/A1200 systems. Fatso may install the command in `C:` for later scripting.

Files and checksums:

```text
HasPCMCIA  SHA256 9dbfb18c4bcdbad05376a5e6c0be3df5556d5cacf5e6c629b9987c201bed21e8
LICENSE    SHA256 ccf5601f04bc5da616b903b65ee4bb5c5fad08820ab0f685b39f9505071c4472
```

HasPCMCIA is MIT licensed. Its source remains in its standalone repository and
is not included on the Fatso distribution ADF.
