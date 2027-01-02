# Server manager

Runs several MechWarrior 3 dedicated servers on one machine and controls them from a web page
in the home network: start, stop, settings, map rotation, next map, ending a round, removing a
player, scores and the log. The game servers themselves are described in
[dedicated-server.md](../../runtime/mw3-re/docs/dedicated-server.md).

It needs Python 3.11 or newer (3.12 on Windows) and nothing else. `mw3server` must be new enough to have the
commands `players` and `kick`.

## Safety

- The page is for the home network only. Everybody outside `allowed_network` gets no answer.
  Never forward its port on the router.
- There is no HTTPS: somebody who can listen in on your network can read the password. Use one
  that you use nowhere else.
- There is one password for all. Five wrong tries lock a computer out for 15 minutes.
- Whoever is signed in can change the game servers, but no other files or programs.

## Installing it on Linux

In an ordinary account (not root), with the game server's package in `~/mw3server` and your
copy of the game's files in `~/mw3server/game`:

1. Copy this folder to `~/server-manager`.
2. Copy `machine.example.toml` to `machine.toml` and change it.
3. Choose the password: `python3 ~/server-manager/server_manager.py set-password
~/server-manager/machine.toml`. To change it later, do the same again.
4. If `mw3server.service` ran a server until now, turn it off:
   `systemctl --user disable --now mw3server`. To keep its settings, make the folder
   `~/server-manager/data/servers/main` and copy `server.toml` there.
5. Start it:

    ```sh
    mkdir -p ~/.config/systemd/user
    cp ~/server-manager/mw3-server-manager.service ~/.config/systemd/user/
    loginctl enable-linger
    systemctl --user daemon-reload
    systemctl --user enable --now mw3-server-manager
    ```

6. Open the page's port (TCP) in the firewall for the home network only, and each game server's
   port (UDP) for the players.

Then open `http://ADDRESS:27980/`.

## Installing it in a container

Put this folder and the unpacked game server package (`mw3server`) beside each other, and build
the image there: `docker build -t mw3-server-manager -f server-manager/Dockerfile .`

Make a folder for the data that belongs to the account of the container (here 1000:1000), with
your copy of the game's files in `game`, and in `machine.toml`:

```toml
program = "/mw3server/mw3server"
game_dir = "/data/game"
data_dir = "/data"
```

```sh
docker run -d --name mw3-servers --restart unless-stopped --init --network host \
  --user 1000:1000 --read-only --tmpfs /tmp:mode=1777,size=256m --cap-drop ALL \
  --security-opt no-new-privileges --memory 5g --stop-timeout 30 \
  --log-opt max-size=10m --log-opt max-file=3 \
  -v /path/to/data:/data mw3-server-manager
docker exec -it mw3-servers python3 /server-manager/server_manager.py set-password /data/machine.toml
```

`/tmp` must be writable for the account, or the lobby works and every round fails.

## The public server list

On the page, each server has the switch **Show this server to everybody in the launcher**. It is
off at first and counts at once. While it is on and the server runs, the manager tells
corecritical.dev every minute, and soon after a change: name, map, number of players, state, game
version and port. It never sends the players' names.

- The list shows no address. Somebody who selects the server in the launcher does get its address,
  because the game needs it to connect.
- The players need a way to the server: its port (UDP) opened in the firewall and forwarded on the
  router to the same port. The list itself does not check that.
- If the list cannot be reached, the page says so and the game goes on. A server that stops is off
  the list at once, and one whose machine fails after two and a half minutes.
- `data/server-list-secret` proves that a report comes from this machine. With a new one the list
  takes the same servers for others, and players lose them from their favourites.

## Good to know

- New settings count from the next start of a server. The page says so until then. They are
  first checked with `mw3server --check-config`; the last file is kept as `server.toml.bak`.
- A server that fails is started again, after 5 seconds at first and at most a minute later.
- Servers that ran when the machine went down run again after it has started.
- When the manager stops, all its game servers stop too.
- A removed server's folder is moved to `data/removed`.

## Changing it

| File                                 | What it does                                   |
| ------------------------------------ | ---------------------------------------------- |
| `server_manager.py`                  | The commands `run` and `set-password`          |
| `machine.py`                         | `machine.toml`, and the list of game servers   |
| `game_server.py`                     | Runs one game server and understands its lines |
| `server_settings.py`, `catalogue.py` | `server.toml`; the game's maps and mechs       |
| `server_list.py`                     | Reports servers to the public list             |
| `web.py`, `passwords.py`             | The page's interface and sign-in               |
| `page/`                              | The page, with the look of the launcher        |

Run `python -m unittest test_server_manager` in this folder. With `MW3SERVER` set to a real
`mw3server`, the lists of maps and mechs are checked, too.

The pictures and fonts come from `tools/mw3-remaster-launcher/Assets`; the fonts' licences are
beside them.
