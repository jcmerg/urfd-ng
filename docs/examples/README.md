# Example programs for urfd

[Deutsch](README.de.md)

Programs that connect to urfd as a [service](../SERVICES.md): a section `[Service.<name>]` in `urfd.ini` says what
each of them may do. They need Python 3.8 and the package websockets (`pip install websockets`). How to set
one up stands at the top of its file.

| File | What it does |
|---|---|
| `urfd_service.py` | The connection to urfd, used by the other three and the start for a program of your own |
| `echo.py` | Sends texts back and plays calls back, for tests |
| `gate.py` | Decides who may listen and talk, and checks passwords; the rules are in a file (`gate.json.example`) |
| `bulletin.py` | Transmits an audio file on a module once a week, in pieces, and lets stations break in between; needs ffmpeg |

The token goes into the environment, where no list of processes shows it:

    URFD_TOKEN=<token> python3 echo.py ws://127.0.0.1:10102/service echo

Over the internet use `wss://` and a proxy with TLS in front of urfd, or a VPN.

## Listening to a module

With `Allow = listen` a program gets the transmissions of its modules, live. urfd keeps nothing of
them, and the dashboard shows the program among the clients of the module. Whoever records or
transcribes a module

- tells its users,
- keeps nothing longer than needed,
- makes no records about single persons.
