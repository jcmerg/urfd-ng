# Beispielprogramme für urfd

[English](README.md)

Programme, die sich als [Dienst](../SERVICES.de.md) mit urfd verbinden: Ein Abschnitt `[Service.<Name>]` in der
`urfd.ini` legt fest, was jedes darf. Sie brauchen Python 3.8 und das Paket websockets
(`pip install websockets`). Wie eines eingerichtet wird, steht am Anfang seiner Datei.

| Datei | Was sie macht |
|---|---|
| `urfd_service.py` | Die Verbindung zu urfd, von den anderen drei benutzt und der Anfang für ein eigenes Programm |
| `echo.py` | Schickt Texte zurück und spielt Anrufe zurück, zum Testen |
| `gate.py` | Entscheidet, wer hören und sprechen darf, und prüft Passwörter; die Regeln stehen in einer Datei (`gate.json.example`) |
| `bulletin.py` | Sendet einmal in der Woche eine Audiodatei auf einem Modul, in Stücken, zwischen denen Stationen zu Wort kommen; braucht ffmpeg |

Das Token kommt in die Umgebung, wo es in keiner Prozessliste steht:

    URFD_TOKEN=<Token> python3 echo.py ws://127.0.0.1:10102/service echo

Über das Internet nur mit `wss://` und einem TLS-Proxy vor urfd oder über ein VPN.

## Ein Modul mithören

Mit `Allow = listen` bekommt ein Programm die Durchgänge seiner Module, live. urfd speichert davon
nichts, und das Dashboard zeigt das Programm unter den Clients des Moduls. Wer ein Modul aufnimmt
oder verschriftlicht,

- sagt es den Nutzern,
- bewahrt nichts länger auf als nötig,
- legt keine Aufzeichnungen über einzelne Personen an.
