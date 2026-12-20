# Read Later sync prototype (RILL-56)

Research code and fixtures for `docs/superpowers/specs/read-later-sync.md`. Nothing here is built
into Rill. It needs only Python 3.9+ and runs entirely in a temporary directory, on loopback.

| File | What it is |
| --- | --- |
| `rlsync.py` | The library model (a state-based CRDT), the storage format and a simulated device |
| `transports.py` | The synchronized-folder and WebDAV transports behind one interface |
| `davserver.py` | A small WebDAV server on 127.0.0.1, the stand-in for a user's WebDAV location |
| `foldersync.py` | A stand-in for a folder synchronization tool between two local folders |
| `library.json` | The small library both simulated devices start from |
| `run_scenarios.py` | The two-device scenarios, a convergence property and `--measure` |
| `expected/` | The library each scenario must end with, identical for both transports |

```
python3 run_scenarios.py                      # every scenario on both transports (CTest: tst_readlatersync_prototype)
python3 run_scenarios.py --transport webdav deleted_item
python3 run_scenarios.py --measure            # sizes and times for a 2,000-item library
python3 run_scenarios.py --update-expected    # after an intended change to the model; review the diff
```
