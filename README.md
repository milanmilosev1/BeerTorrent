# BeerTorrent

A simplified BitTorrent system for Windows, written in C++ with WinSock and Win32 threads. A file is split into pieces, and every peer downloads pieces from several other peers while sharing the ones it already has.

| Program | What it does |
|---|---|
| `Tracker.exe` | Keeps track of which peers share which file and which pieces they have. It never stores the file itself. |
| `Peer.exe` | Downloads and shares a file. A peer that has the whole file is a **seeder**; one that is still downloading is a **leecher**. |
| `TrackerStress.exe` | Simulates many peers to load-test the tracker. |

Every piece is checked against its SHA-1 hash from the `.torrent` file before it is written to disk.

## Build

You need Windows 10 or 11 and Visual Studio 2026 with the **Desktop development with C++** workload (platform toolset v145).

**In Visual Studio:** open `BeerTorrent.slnx`, select **Release | x64** and choose **Build > Build Solution**.

**From the command line:** open *Developer PowerShell for VS* in the project folder and run:

```powershell
msbuild BeerTorrent.slnx /p:Configuration=Release /p:Platform=x64
```

The programs are created in `x64\Release` (or `x64\Debug` for a Debug build).

## Run

Run these from the project folder, each in its own PowerShell window. The example shares a file called `movie.mp4`.

**1. Start the tracker**

```powershell
.\x64\Release\Tracker.exe run 6000
```

**2. Create the torrent and start the seeder**

```powershell
.\x64\Release\Peer.exe create movie.mp4
.\x64\Release\Peer.exe run movie.mp4.torrent movie.mp4 7000 --tracker 127.0.0.1:6000
```

**3. Start one or more leechers**, each with its own file name and port

```powershell
.\x64\Release\Peer.exe run movie.mp4.torrent copy1.mp4 7001 --tracker 127.0.0.1:6000
.\x64\Release\Peer.exe run movie.mp4.torrent copy2.mp4 7002 --tracker 127.0.0.1:6000
```

A leecher prints `DOWNLOAD COMPLETE` when it has the whole file, then keeps sharing it. If you stop it earlier and run the same command again, it keeps the pieces it already has.

Stop any program with `q` or Ctrl+C.

**4. Check the downloaded file** (optional)

```powershell
.\x64\Release\Peer.exe verify movie.mp4.torrent copy1.mp4
```

### On several computers

All computers must be on the same network (Wi-Fi or Ethernet).

1. Find the IPv4 address of the tracker's computer with `ipconfig`, for example `192.168.1.10`.
2. Allow the tracker's and peers' ports through Windows Firewall. In PowerShell as administrator, on every computer:
   ```powershell
   New-NetFirewallRule -DisplayName "BeerTorrent" -Direction Inbound -Protocol TCP -LocalPort 6000,7000-7010 -Action Allow -Profile Private
   ```
3. Copy `Peer.exe` (Release build) and the `.torrent` file to the other computers.
4. Use the tracker's address instead of `127.0.0.1`:
   ```powershell
   .\Peer.exe run movie.mp4.torrent copy.mp4 7001 --tracker 192.168.1.10:6000
   ```

A peer on the same computer as the tracker can keep using `--tracker 127.0.0.1:6000`: the tracker gives the other computers that computer's network address instead of `127.0.0.1`. Use `--ip` only if the others must use a different address (for example behind NAT):

```powershell
.\x64\Release\Peer.exe run movie.mp4.torrent movie.mp4 7000 --tracker 192.168.1.10:6000 --ip 192.168.1.10
```

If Windows reports a missing `VCRUNTIME140.dll`, install the Microsoft Visual C++ Redistributable (x64).

### Commands and options

| Command | Description |
|---|---|
| `Peer.exe create <file> [piece_size_KB]` | Creates `<file>.torrent`. Piece size is 16 to 1024 KB, 256 by default. |
| `Peer.exe info <file.torrent>` | Prints the contents of a torrent |
| `Peer.exe verify <file.torrent> <file>` | Checks every piece of a file |
| `Peer.exe run <file.torrent> <file> <port> [options]` | Downloads and shares the file |
| `Tracker.exe run [port] [options]` | Starts the tracker, on port 6000 by default |

| Option of `Peer.exe run` | Description |
|---|---|
| `--tracker ip:port` | Find other peers through this tracker |
| `--ip address` | Address that other peers should use for this peer |
| `--linger N` | Exit N seconds after the download completes |
| `ip:port ...` | Download from these peers, with or without a tracker |

| Option of `Tracker.exe run` | Description |
|---|---|
| `--seconds N` | Exit after N seconds |
| `--timeout N` | Remove peers that are silent for N seconds (30 by default). Peers announce every 10 seconds, so use more than 10. |

## Tests

Build the solution first, then run the tests from the project folder. The scripts print their results in Serbian.

| Test | Build | What it checks |
|---|---|---|
| Self-test | Any | The tracker's peer registry, without a network |
| Stress test 1 | Release | Tracker with 10, 50, 100 and 500 simulated peers |
| Stress test 2 | Release | One seeder and 1, 5, 10 and 20 leechers sharing a 500 MB file |
| Memory test | Debug | Memory leaks in the tracker, seeder and two leechers |

**Self-test**

```powershell
.\x64\Release\Tracker.exe selftest
```

**Stress test 1** (about a minute)

```powershell
powershell -ExecutionPolicy Bypass -File tests\stress_test1.ps1
powershell -ExecutionPolicy Bypass -File tests\stress_test1.ps1 -Peers "10,50" -Seconds 5
```

**Stress test 2** (needs up to about 11 GB of free disk space with 20 leechers)

```powershell
powershell -ExecutionPolicy Bypass -File tests\stress_test2.ps1
powershell -ExecutionPolicy Bypass -File tests\stress_test2.ps1 -Leechers "1,5" -SizeMB 100
```

**Memory test** (about 40 seconds, needs the **Debug** build)

```powershell
powershell -ExecutionPolicy Bypass -File tests\memory_test.ps1
```

Each script prints a table, and saves it as CSV together with the logs in `%TEMP%\beertorrent_stress1`, `%TEMP%\beertorrent_stress2` or `%TEMP%\beertorrent_memtest`. These folders are not deleted automatically.

## Project structure

| Folder | Contents |
|---|---|
| `Common/` | Protocol, sockets, SHA-1, torrent format, thread pool, ring buffer and other data structures |
| `Tracker/` | Tracker |
| `Peer/` | Peer: download, upload and communication with the tracker |
| `TrackerStress/` | Simulated peers for stress test 1 |
| `tests/` | Test scripts |

## Limitations

- IPv4 addresses only, no host names
- No encryption or authentication, so use it only on networks you trust
- No automatic port forwarding: peers outside the local network need manual port forwarding or a VPN

## License

Apache License 2.0, see [LICENSE.txt](LICENSE.txt).
