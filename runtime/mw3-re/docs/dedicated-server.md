# The dedicated server

`mw3server` hosts free-for-all rounds for 2 to 8 players without playing itself. The rounds
run on the server: a player whose connection drops can come back into the same round, and the
round goes on without them until then.

## Playing on one

Every player needs a game version that fits the server's. With another one, the lobby says
"Server needs another game version.", and the server sends the player away after 15
seconds. The others play on without that player.

Mods that change the gameplay must be turned off. Those that only change how the game looks
or sounds can stay on.

1. Start the game and choose MULTIPLAYER.
2. Enter your name. Two players on a server cannot have the same one.
3. Type the server's address as `address:port` (the host tells you, for example
   `203.0.113.5:27930`), press FIND GAME, choose the server in the list and press JOIN.
4. In the lobby, choose your mech in the MECHLAB. The server may not allow every mech; it
   then says so and gives you another one.
5. The round starts when the timer runs out, or a few seconds after everybody has ticked
   READY. Everybody waits until all have loaded the map.

If you join while a round runs, you get a mech in it at once, unless the server is set to let
newcomers wait for the next round. If your connection drops, stay in the arena: the game comes
back by itself. If the game itself was closed, start it again and join with the same name
within two minutes.

When something goes wrong, send the host the time, what you saw and the file `mw3.log` from
the game's data folder.

## Hosting one

You need the server's two programs, `mw3server` and `mw3world`, in one folder; the files of
your own copy of MechWarrior 3; and a UDP port that the players can reach.

**Package.** On Linux, `tools/linux/make-server-package.sh BUILD_DIR OUTPUT.tar.gz` builds the
server and packs it. On Windows, build `mw3server`; `mw3world.exe` is built beside it.

**Game files.** The server reads the game's folder `zbd` and `Mech3Msg.dll`. Copy them from
your own installed copy. They are not in the package, and must not be passed on.
The server says at its start if files are missing.

**Settings.** Copy `server.example.toml` to `server.toml` and change what you need. At least:

- `address`: the computer's own IPv4 address on the network that the players come from.
  `127.0.0.1`, the default, lets in nobody from outside. Behind a router, this is the
  computer's address in the home network.
- `game_dir`: the folder with `zbd` in it.

Leave the lines out whose default values suit you. Check the file with
`mw3server --check-config server.toml`.

**Network.** Players reach the server over one UDP port, 27930 unless the settings say
otherwise. Open it in the computer's firewall, and forward it on the router if the players come
over the internet.

**Starting.** `mw3server --config server.toml` runs until Ctrl+C. If another program starts it
with a pipe as its input, it takes commands from there, and stops when that pipe closes. As a
service on Linux, with the package unpacked to `~/mw3server` in an ordinary account (not root):

```sh
mkdir -p ~/.config/systemd/user
cp ~/mw3server/mw3server.service ~/.config/systemd/user/
loginctl enable-linger          # so that it also runs when nobody is logged in
systemctl --user daemon-reload
systemctl --user enable --now mw3server
journalctl --user -u mw3server -f
```

To change the settings, edit the file and run `systemctl --user restart mw3server`. That ends
the running round. For a new version, stop the service, replace the two programs and start it
again; all players then need the same new version.

**Commands.** A program that started the server with a pipe as its input can send it these
lines:

| Command | What it does |
|---|---|
| `load`, `unload` | Starts a round now; ends the running one |
| `maps`, `map c1mp1` | Shows the rotation; chooses the next map |
| `players` | Lists the connected players, as `Player 7 NAME`, then `Players Listed 1` |
| `kick 7` | Removes pilot 7, whose place becomes free, also while its connection is lost; the player can join again by hand |

**Log.** The server writes one line for each event, among them:

| Line | Meaning |
|---|---|
| `Listening ADDRESS 0/8` | It is up |
| `Players 3/8` | Somebody has come or gone |
| `Lobby Timer 60` | The next round starts in 60 seconds |
| `World Loading 4`, `Round Active 4` | Round 4 is being loaded; it has begun |
| `Pilot Away 4 7`, `Pilot Returned 4 7` | Pilot 7 has lost the connection to round 4; is back |
| `Round Result 4 winner 7 ...` | Who has won, and the scores |
| `World Ended 4 kill_limit` | Round 4 is over, and why |
| `Pilot Dropped 7 other_version` | Pilot 7's game does not fit this server |
| `Pilot Dropped 7 operator` | Pilot 7 was removed with the command `kick 7` |
| `Map Rotation Stopped` | No map could be loaded; look at the game files and restart |

A round whose world fails ends with `World Failed`, and the next one starts as usual.

**Limits for now.** Free-for-all only; up to 8 players; only the game's own ten multiplayer
maps; no password and no list of servers. A player who was removed can join again. Somebody
who means harm can take up all places. So give the address only to people you know, and do not publish it.
