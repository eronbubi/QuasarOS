<div align="center">

<img src="docs/banner.jpg" alt="Booting QuasarOS 1.0" width="100%">

# QuasarOS

**Windows 11, das aussieht und sich bedient wie macOS 27.**<br>
Liquid Glass, Menüleiste, Dock, Ampeln, Spotlight, Kontrollzentrum und ein eigener Finder in Rust.
Darunter bleibt alles Windows, und ein Tastendruck bringt Windows genau so zurück, wie es war.

<p>
  <img alt="Windows 11" src="https://img.shields.io/badge/Windows-11-0078D4?style=for-the-badge&logo=windows11&logoColor=white">
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white">
  <img alt="Rust" src="https://img.shields.io/badge/Rust-Dateien-000000?style=for-the-badge&logo=rust&logoColor=white">
  <img alt="Direct3D 11" src="https://img.shields.io/badge/Direct3D-11-5E5E5E?style=for-the-badge">
  <img alt="Version" src="https://img.shields.io/badge/Version-3.1.1-34C759?style=for-the-badge">
  <a href="LICENSE"><img alt="Lizenz: nutzen und teilen" src="https://img.shields.io/badge/Lizenz-nutzen_%26_teilen-FF9500?style=for-the-badge"></a>
</p>

<p>
  <a href="https://github.com/eronbubi/QuasarOS/releases/latest/download/QuasarOS-Windows-x64.zip"><img alt="Download für Windows" src="https://img.shields.io/badge/Download-QuasarOS_für_Windows-0A84FF?style=for-the-badge&logo=windows11&logoColor=white" height="40"></a>
  <a href="#mit-claude-einrichten"><img alt="Mit Claude einrichten" src="https://img.shields.io/badge/Mit_Claude-einrichten-D97757?style=for-the-badge&logo=claude&logoColor=white" height="40"></a>
</p>

<a href="#neu-in-31">Neu in 3.1</a> ·
<a href="#installieren">Installieren</a> ·
<a href="#highlights">Highlights</a> ·
<a href="#so-sieht-es-aus">Screenshots</a> ·
<a href="#aus-dem-quellcode-bauen">Bauen</a> ·
<a href="#tastenkürzel">Tastenkürzel</a> ·
<a href="#sicherheit-und-beenden">Sicherheit</a> ·
<a href="#grenzen">Grenzen</a> ·
<a href="#lizenz">Lizenz</a>

</div>

<br>

<img src="docs/desktop.jpg" alt="QuasarOS-Schreibtisch mit Menüleiste, Dock, Dateien und QuasarOS-Einstellungen" width="100%">

<br>

## Neu in 3.1.1

* **Aus dem Dock entfernen**: Rechtsklick auf eine angeheftete oder zuletzt benutzte App → „Aus dem Dock entfernen“.
  Bisher ließen sich nur angeheftete Apps über Optionen → „Im Dock behalten“ lösen, zuletzt benutzte gar nicht.
* Zuletzt benutzte Apps, die inzwischen deinstalliert sind, verschwinden aus dem Dock.
* Eine App, die Fenster unter zwei Kennungen öffnet (zum Beispiel ein Editor mit eigenem Hilfsprogramm), steht nur noch
  einmal unter den zuletzt benutzten Apps.
* Ein absichtlich geleertes Dock bleibt leer und holt beim nächsten Start nicht wieder die Apps der Windows-Taskleiste.

## Neu in 3.1

| | |
|---|---|
| **Markieren** | Klick auf das Vorschaubild nach einem Bildschirmfoto (oder auf die Dynamic Island) öffnet „Markieren“: Stift, Textmarker, Pfeil, Rahmen, Ellipse, Text, Verpixeln für private Stellen und Zuschneiden, mit Rückgängig, Kopieren und Sichern. Auch in Quick Look, in der Vorschau von Dateien (Leertaste) und mit Rechtsklick in Dateien für jedes Bild („Markieren“); andere Bilder bleiben unverändert, das Ergebnis landet als „… (markiert).png“ daneben. Tasten 1 bis 8 wählen das Werkzeug. |
| **Live Text** | „Text kopieren“ in Markieren, Quick Look und der Vorschau von Dateien erkennt den Text in Bildern und Bildschirmfotos (Strg+Umschalt+C in Markieren). Die Texterkennung von Windows läuft auf dem PC, nichts wird hochgeladen; erkannt werden die für dich installierten Sprachen. |
| **Uhr** | Neue App wie die Uhr am Mac: Weltuhr mit bis zu sechs Städten, Wecker mit Wochentagen, eigenem Ton und Schlummern (klingeln auch bei geschlossenem Fenster, mit Mitteilung in der Dynamic Island), Stoppuhr mit Runden, Timer mit Vorwahlen. In Spotlight startet „Timer 10 min“ einen Timer und „Wecker 7:30“ stellt einen Wecker. Der Timer läuft sichtbar in der Dynamic Island; neues Widget „Wecker“, und die Widgets „Timer“ und „Stoppuhr“ zeigen dieselben wie die App. |
| **Kurzbefehle** | Eigene Abläufe ohne Code: App, Website oder Datei öffnen, hell oder dunkel, Lautstärke, StandBy, PC sperren, Bildschirmfoto, Schreibtisch zeigen, Mitteilung, Timer, Notiz, Erinnerung (auch „morgen 9 Uhr …“), Termin, Wecker, Warten. Ein Kurzbefehl läuft von Hand (App, Spotlight, Widget „Kurzbefehle“), beim Start von QuasarOS oder jeden Tag zu einer Uhrzeit an gewählten Wochentagen. Vorlagen „Arbeitsbeginn“ und „Gute Nacht“. Die Kurzbefehle bleiben auf dem PC und werden nicht synchronisiert. |
| **Farb-Tags und „Zuletzt benutzt“ in Dateien** | Rechtsklick → Tags: sieben Farben wie im Finder, als Punkte in Liste und Symbolansicht. Die Seitenleiste zeigt unter „Tags“ alles mit einer Farbe; ein Rechtsklick dort benennt einen Tag um („Arbeit“ statt „Gelb“). Die Tags liegen in `file-tags.txt` neben `settings.ini`, die Dateien selbst bleiben unverändert; Umbenennen, Verschieben und Kopieren in Dateien nimmt die Tags mit. In Spotlight zeigt „Rot“ (oder „#rot“) alle roten Dateien. Neu in der Seitenleiste ist außerdem „Zuletzt benutzt“: die zuletzt geöffneten Dateien, neueste zuerst. |
| **Umrechnen in Spotlight und im Rechner** | „10 km in mi“, „72 °F in °C“, „5 GB in MiB“, „100 km/h in mph“: Länge, Gewicht, Volumen, Tempo, Fläche, Datenmengen, Zeit, Temperatur, Energie und Druck, ohne Internet. Eingabetaste kopiert das Ergebnis. Im Rechner zeigt der Knopf ⇄ den Wert gleich in einer anderen Einheit. |
| **Aktionen in Spotlight** | „Notiz: Milch kaufen“ legt eine Notiz an, „Erinnerung morgen 9 Uhr Zahnarzt anrufen“ eine Erinnerung mit Datum, „Termin Freitag 14 Uhr Team“ einen Termin, „Timer 10 min“ startet einen Timer, „Wecker 7:30“ stellt einen Wecker, mit der Eingabetaste, ohne eine App zu öffnen. „Wetter“ zeigt das Wetter am Ort der Wetter-Widgets, „Uhrzeit in Tokio“ die Uhrzeit dort, „heute“ die Termine des Tages, „255 in hex“ rechnet Zahlensysteme um. |
| **Kalender und Erinnerungen** | Termine per Maus verschieben (Woche, Tag, Monat), die Dauer an der Unterkante ziehen, auf einer freien Stelle ziehen für einen neuen Termin, Strg+D dupliziert, Strg+Z nimmt die letzte Änderung zurück. „+“ legt einen schnellen Termin aus einem Satz an („Freitag 14 Uhr Team“). Erinnerungen versteht „Zahnarzt morgen 10 Uhr“ und zeigt im Dock die Zahl der fälligen. |
| **Rechner für Programmierer** | Neuer Modus (Strg+3) wie am Mac: 64-Bit-Zahlen in Hex, Dezimal und Oktal, AND, OR, XOR, NOT, Verschieben, Rotieren, ein Raster mit allen Bits zum Anklicken. In Spotlight rechnet „255 in hex“ Zahlensysteme um. |
| **Schnelle Notiz** | Neue Aktion für die aktiven Ecken (Einstellungen → Schreibtisch & Dock): eine neue Notiz, sofort bereit zum Tippen. Leer gelassen verschwindet sie wieder. |
| **Zuletzt benutzte Apps und Kennzeichen im Dock** | Wie am Mac: bis zu drei zuletzt geschlossene Apps stehen hinter einer Trennlinie im Dock, und Erinnerungen zeigt ein rotes Kennzeichen mit der Zahl der heute fälligen. Beides abschaltbar unter Schreibtisch & Dock. |

## Neu in 3.0.1

Mehr Kontrolle über den QuasarOS-Account, in der App und auf der Website:

* **Passwort ändern**: mit dem aktuellen Passwort. Alle anderen Geräte werden abgemeldet; der Datenschlüssel
  bleibt gleich, nichts muss neu hochgeladen werden.
* **Neuer Wiederherstellungsschlüssel**: ersetzt den alten sofort, zum Beispiel wenn er irgendwo gelandet ist,
  wo er nicht hingehört. Wird einmal angezeigt.
* **Geräte**: Die App zeigt alle angemeldeten PCs und Browser und kann alle anderen abmelden.
* Auf der Website lassen sich die Notizen nach dem Neuladen mit dem Passwort wieder entsperren.
* **Sicherer synchronisieren**: Eine offene Notiz oder Erinnerung speichert nach dem Sync nicht mehr ihren alten
  Text über den neuen. Dock-Pins und Widgets werden als Ganzes zusammengeführt (keine Lücken mehr), eine Datei,
  die gerade gesperrt ist, kommt beim nächsten Mal dran, statt als „gelöscht“ zu gelten, und Abmelden und wieder
  Anmelden behält, was dazwischen geändert wurde.
* Die Widgets „Nächste Termine“, „Notizen“ und „Bildschirmzeit“ verschwanden nach einem Neustart von QuasarOS;
  sie bleiben jetzt erhalten.

## Neu in 3.0

Das größte Update bisher: sieben eigene Apps, Stage Manager, Quick Look und ein QuasarOS-Account, der alles
Ende-zu-Ende verschlüsselt auf alle PCs bringt. Die Apps liegen in „Apps“, in Spotlight und im Dock, sobald
sie offen sind.

| | |
|---|---|
| **Notizen** | Ordner, angeheftete Notizen, Checklisten, Suche, „Zuletzt gelöscht“ (30 Tage). Die erste Zeile ist der Titel. |
| **Erinnerungen** | Listen mit Farben, intelligente Listen (Heute, Geplant, Alle, Markiert, Erledigt), Datum und Uhrzeit, Priorität, Markierung. Fällige Erinnerungen melden sich in der Dynamic Island. Die Einträge des alten Erinnerungen-Widgets ziehen einmal in die App um. |
| **Kalender** | Monat, Woche und Tag, eigene Kalender und Termine mit Wiederholung und Hinweis. Termine per Maus verschieben, „+“ legt einen schnellen Termin aus einem Satz an („Freitag 14 Uhr Team“). Kalender aus Outlook, Google oder iCloud per ICS-Link abonnieren (alle 30 Minuten neu, nur lesen). |
| **Rechner** | Einfach, wissenschaftlich und für Programmierer (Hex, Dezimal, Oktal, AND/OR/XOR, Verschieben, 64-Bit-Raster), Verlauf, Speicher, Grad und Bogenmaß. Rechnen geht auch über die Tastatur, zum Beispiel `2(3+4)^2`. |
| **Aktivitätsanzeige** | Prozesse mit CPU, Speicher, GPU, Datenträger und Netzwerk, Verläufe, Prozesse beenden (mit Rückfrage). |
| **Bildschirmzeit** | Wie lange welche App vorne war, pro Tag und Woche, Limits mit Hinweis. Die Daten bleiben auf dem PC; aufzeichnen lässt sich ausschalten. |
| **QuasarOS-Account** | Einstellungen, Dock, Glas, Widgets, Notizen, Erinnerungen und Kalender auf allen PCs. Siehe unten. |
| **Stage Manager** | Kontrollzentrum → Stage Manager: Die App vorne bleibt, die anderen warten links als kleine Vorschau. Klick wechselt, Shift-Klick holt eine App dazu. |
| **Quick Look** | Leertaste auf eine Datei im Explorer, auf dem Schreibtisch oder in DesktopAppy: Bilder, Videos, Musik, Text und Code, PDF- und Office-Vorschau, Ordner. Pfeiltasten blättern, „Öffnen mit …“ startet die passende App. |
| **Emojis** | Strg+Win+Leertaste öffnet die Emoji-Auswahl am Textcursor, mit Suche auf Deutsch und Englisch und zuletzt benutzten. |
| **Einrichtungsassistent** | Beim ersten Start: Sprache, Erscheinungsbild, Hintergrundbild, Schreibtisch, Quasar Intelligence und Account. Wer schon QuasarOS hatte, sieht einmal „Neu in 3.0“. Jederzeit unter Einstellungen → Allgemein. |
| **Dynamische Hintergrundbilder** | Das gewählte QuasarOS-Bild folgt der Tageszeit: Morgendämmerung, Morgen, Tag, Abend, Nacht. Einstellungen → Hintergrundbild → Dynamisch. |
| **Sichern und übertragen** | Einstellungen → Allgemein: eine Datei (`.quasarbackup`) mit Einstellungen, Dock, Widgets, Notizen, Erinnerungen und Kalendern, zum Wiederherstellen auf einem anderen PC. |
| **Spotlight und Widgets** | Spotlight findet Notizen, Erinnerungen und Termine. Neue Widgets: Nächste Termine, Notizen, Bildschirmzeit; das Erinnerungen-Widget zeigt die App. |

### QuasarOS-Account

* Anmelden oder Account erstellen in der App „QuasarOS-Account“ (auch Einstellungen → Allgemein). Verwalten,
  Geräte abmelden, Notizen im Browser lesen und den Account löschen geht auf
  [quasaros-account.vercel.app](https://quasaros-account.vercel.app).
* **Ende-zu-Ende verschlüsselt**: Aus dem Passwort leitet der PC zwei Schlüssel ab (PBKDF2-SHA256, 600 000
  Runden). Einer meldet an, der andere öffnet den Datenschlüssel. Jede Datei wird auf dem PC mit AES-256-GCM
  verschlüsselt; der Server sieht weder Passwort noch Inhalte.
* **Wiederherstellungsschlüssel**: Beim Erstellen einmal angezeigt. Wer Passwort und Schlüssel verliert, kommt
  nicht mehr an die Daten im Account; auf den PCs bleibt alles. Wer den Schlüssel und die E-Mail kennt, kann die
  Daten lesen: offline aufbewahren. Ein neuer Schlüssel (App → Sicherheit) macht den alten sofort ungültig.
* **Passwort und Geräte**: App → Sicherheit ändert das Passwort und meldet dabei alle anderen Geräte ab;
  App → Geräte zeigt, wo der Account angemeldet ist.
* **Was synchronisiert wird**: pro PC wählbar. KI, Stimme und was nur zu einem PC gehört, bleibt dort. Ändern
  zwei PCs gleichzeitig, wird pro Einstellung und pro Eintrag zusammengeführt.
* Die Anmeldung liegt mit Windows-DPAPI geschützt in `account.dat` im Datenordner.

## Neu in 2.6

2.6.1: Sieben QuasarOS-Hintergrundbilder zur Auswahl (Kugeln, Blau, Silber, Blüte, Brücke, Prisma, Azur), neues Standardbild „Kugeln“. Die Bilder stecken in QuasarOS.exe, kommen also auch über das Update in der App. Auswählen unter Einstellungen → Hintergrundbild; „Windows“ nimmt wieder das eigene Bild.

| | |
|---|---|
| **StandBy frei gestalten** | Rechtsklick in StandBy oder Einstellungen → Sperrbildschirm → „StandBy gestalten …“ öffnet einen Editor: oben die Seite als Vorschau, unten elf Bereiche. Jede Änderung ist sofort zu sehen. |
| **Designs** | Acht fertige Designs (Minimal, Kräftig, Retro-Flip, Editorial, Sport, Terminal, Pastell, Mono) und vier Plätze für eigene. Ein Design ändert nur das Aussehen, Seiten, Widgets und Fotos bleiben. |
| **Uhr und Schrift** | Sieben Uhren: Digital, Gestapelt, Flip-Karten, Analog (Klassisch, Minimal, Sport, Römisch), Wörter („Es ist zwanzig vor acht“, Deutsch und Englisch), Punktmatrix und Umriss. Alle Windows-Schriften der Auswahl, Stärke von 100 bis 900, Größe 40 bis 200 %, 24 Stunden, Sekunden, drei Datumsformate. |
| **Farben und Hintergrund** | Eigene Farben für Uhr, Datum, Akzent, Hintergrund und Nacht (Vorlagen, Farbton, Sättigung, Helligkeit), auf Wunsch wandernd. Hintergrund Schwarz, Farbe, Hintergrundbild (auch unscharf und abgedunkelt) oder bewegt: Sterne, Linien, schwebende Punkte. |
| **Anordnung** | Uhr, Datum, Wetter, Akku und Musik frei ziehen; sie rasten an der Mitte, an Dritteln und aneinander ein. Das Mausrad ändert die Größe. Fünf fertige Anordnungen. |
| **Animationen** | Ziffern rollen, klappen, blenden über, schieben oder federn; Flip-Karten klappen echt um. Seiten wischen, blenden oder zoomen. Gleitender Sekundenzeiger, blinkender Doppelpunkt, Atmen und ein Einbrennschutz, der alles unmerklich wandern lässt. |
| **Sechs Seiten** | Uhr, Widgets (eins bis drei aus allen 58, nebeneinander, groß und klein oder als Stapel, der selbst weiterblättert), Fotos (eigener Ordner, Überblenden, Ken Burns oder Schieben, Uhr darauf), Musik mit Steuerung, Weltuhr (bis vier Städte) und Kalender. Jede Seite an oder aus, Reihenfolge frei. |
| **Nacht** | Nicht mehr fest rot: aus, dimmen, rot oder eigene Farbe, Zeitraum frei wählbar. |
| **Softwareupdate** | „Jetzt suchen“ antwortet jetzt immer sichtbar: oben rechts erscheint „Nach Updates suchen …“, danach die neue Version, „QuasarOS … ist aktuell.“ oder „Keine Verbindung zu GitHub“. Bisher blieb es still, wenn schon die neueste Version lief. |

## Neu in 2.5

| | |
|---|---|
| **Widgets bearbeiten** | Rechtsklick auf ein Widget: Größe (Klein oder Mittel, dazu 80 bis 150 %), „Farbe und Stil …“ mit eigenem Stil (Standard, Dunkel, Klar, Getönt), Farbe, Stärke und Deckkraft pro Widget, Städte der Weltuhr, „Widgets ausrichten“. Beim Ziehen rasten Widgets an den anderen und am Rand ein, Hilfslinien zeigen es. |
| **Smart Stack** | Ein Widget auf ein anderes gleicher Form ziehen: Beide liegen übereinander, das Mausrad blättert, Punkte am Rand zeigen die Position. „Aus dem Stapel lösen“ holt eines wieder heraus. |
| **Hardware-Widget** | Prozessor-Auslastung, Grafik-Auslastung, Grafik-Temperatur und Grafikspeicher, RAM in GB. Die Werte kommen von Windows selbst, ohne Treiber und ohne Adminrechte. Die Prozessor-Temperatur gibt Windows ohne Kernel-Treiber nicht heraus: Sie erscheint, wenn [HWiNFO](https://www.hwinfo.com) (mit „Shared Memory Support“) oder [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor) läuft, sonst steht „–“ da. |
| **Zwischenablage in Spotlight** | Spotlight zeigt beim Öffnen die zuletzt kopierten Texte und Bilder, Eingabe legt sie wieder in die Zwischenablage; beim Tippen werden passende Texte mitgesucht. Bis zu 50 Einträge, nur im Arbeitsspeicher, nie auf der Festplatte; Kopien aus Passwort-Managern werden übersprungen. Abschaltbar und löschbar unter Tastatur → Zwischenablage. |
| **Kontrollzentrum anpassen** | „Steuerelemente bearbeiten …“: Steuerelemente entfernen, neue hinzufügen (Bildschirmfoto, Sperren, Stromsparmodus, Live-Glas, Töne, DesktopAppy, Mikrofon, Rechner, Schreibtisch, StandBy) und per Ziehen umsortieren. |
| **StandBy** | Nach einer Pause (2 bis 30 Minuten) zeigt der Bildschirm eine große Uhr (Digital, Analog oder Schmal, in sieben Farben), zwei Widgets nach Wahl oder die Fotos aus „Bilder“. Pfeiltasten oder Mausrad wechseln die Seite, jede andere Taste, ein Klick oder die Maus beendet StandBy. Nachts gedämpft rot. Nicht über Vollbild-Apps, Spielen und Videos. Einstellungen → Sperrbildschirm → StandBy. |

## Neu in 2.4

| | |
|---|---|
| **DesktopAppy** | Der ganze Schreibtisch in einem App-Fenster: Ordner, Dateien und Apps im Mac-Look, mit Suche (einfach lostippen), Sortieren nach Name, Art oder Datum und Scrollen. Alles, was der Schreibtisch kann, geht auch hier: Doppelklick öffnet, Ziehen und Ablegen mit anderen Apps, Umbenennen, Papierkorb, Kopieren und Einsetzen, neuer Ordner, Rechtsklick-Menü. Öffnen über das Symbol im Dock, Rechtsklick auf den Schreibtisch → „DesktopAppy öffnen“ oder eine aktive Ecke. |
| **Aufgeräumter Schreibtisch** | „Schreibtisch nur in DesktopAppy“ (Rechtsklick auf den Schreibtisch oder Einstellungen → Schreibtisch & Dock): Der Schreibtisch zeigt nur noch Hintergrundbild und Widgets, Dateien, Ordner und Apps liegen im Fenster. Verschoben wird nichts, die Dateien bleiben im Ordner „Desktop“; ausschalten bringt alles an seinen alten Platz zurück. |

## Neu in 2.3

| | |
|---|---|
| **Anpassen wie in iOS 26** | Rechtsklick auf den Schreibtisch → „Anpassen …“ (oder Einstellungen → Erscheinungsbild): Symbole und Widgets in **Standard**, **Dunkel**, **Klar** (durchsichtiges Glas) oder **Getönt** (farbiges Glas) mit Regenbogen-Regler für die Farbe und Regler für die Stärke, dazu Hell, Dunkel oder Auto (dunkel von 19 bis 7 Uhr). Gilt für Dock, Apps-Raster, Spotlight, App-Umschalter, Schreibtisch-Ordner und alle Widgets. Windows-Apps liefern nur ein Bild pro Symbol, darum werden die Varianten Dunkel, Klar und Getönt aus diesem Bild berechnet. |
| **50 neue Widgets** | 57 Widgets in acht Gruppen, die Galerie zeigt sie nach Gruppen. **Uhr:** Weltuhr, Digitaluhr, Stoppuhr, Timer, Countdown, Kalenderwoche, Jahres- und Tagesfortschritt, Mondphase. **Kalender:** Tag groß, Woche, Schweizer Feiertage. **Wetter:** stündlich, 5 Tage, UV-Index, Luftqualität, Sonnenauf- und -untergang, Wind. **System:** Prozessor- und RAM-Verlauf, Laufwerke, Netzwerk-Tempo, WLAN, IP-Adresse, Betriebszeit, Top-Apps, Bildschirm, Windows-Version. **Dateien:** zuletzt geöffnet, neueste Downloads, Bildschirmfotos, Papierkorb, Lieblingsordner, Speicherplatz. **Apps:** Favoriten aus dem Dock, zuletzt benutzt, Kurzbefehle, Schalter, Quasar fragen. **Produktivität:** Erinnerungen, Pomodoro, Zähler, Gewohnheiten, Wasser, Zitat des Tages. **Medien:** Lautstärke, Fotos, Musik groß, Audioausgabe, Mikrofon. |

## Neu in 2.2

| | |
|---|---|
| **Mac-Schreibtisch** | QuasarOS zeichnet den Schreibtisch selbst: blaue Mac-Ordner, Dokumentseiten mit Dateityp, Vorschaubilder für Fotos, Videos und PDFs. Das Raster beginnt oben rechts, markierte Symbole bekommen den grauen Rahmen und die farbige Namens-Pille. Ziehen und Ablegen (auch mit anderen Apps), Umbenennen mit Enter oder F2, Papierkorb mit Entf, „Aufräumen nach“ und „Stapel verwenden“. Abschaltbar unter Schreibtisch & Dock → „Mac-Schreibtisch“. |
| **Widgets** | Uhr, Kalender, Batterie, Notiz, Musik, System (Prozessor, RAM, SSD) und Wetter auf dem Schreibtisch. Rechtsklick → „Widgets bearbeiten …“ öffnet die Galerie; Widgets lassen sich frei verschieben, vergrößern und entfernen. Liegen Fenster davor, werden sie ruhig und einfarbig wie in macOS. Das Wetter kommt von [Open-Meteo](https://open-meteo.com) (ohne Konto); gesendet wird nur der eingetippte Ort. |
| **Dateien: neueste Downloads oben** | Neue Sortierung „Hinzugefügt am“; Downloads zeigt standardmäßig die neuesten Dateien zuerst. Jeder Ordner merkt sich seine eigene Sortierung. |

## Neu in 2.1

| | |
|---|---|
| **Echtes Liquid Glass** | Dock, Menüleiste und Menüs zeigen live, was hinter ihnen liegt, auch Fenster und Videos, und QuasarOS bleibt trotzdem in Aufnahmen sichtbar. Möglich macht das Windows.Graphics.Capture pro Fenster (ohne gelben Rahmen). |
| **Mit Quasar sprechen** | Mikrofon im Eingabefeld des Assistenten oder zweimal Strg drücken und halten: sprechen, loslassen, fertig. [whisper.cpp](https://github.com/ggml-org/whisper.cpp) erkennt die Sprache auf diesem PC (Whisper small, Deutsch, Englisch und viele mehr). Das Mikrofon ist nur an, solange du sprichst. |
| **Grüner Knopf wie am Mac** | Klick: echtes Vollbild, Dock und Menüleiste kommen am Bildschirmrand hervor. Zeiger auf dem Knopf lassen: Menü mit Vollbild, Hälften, Vierteln, Füllen, Zentrieren und „Zurück zur vorherigen Größe“. Das Andocken von Windows am Rand bleibt. |
| **Symbole von Apps in der Menüleiste** | Discord, Steam, OneDrive und Co. erscheinen oben rechts wie am Mac, mit Klick, Rechtsklick und Doppelklick. Was nicht passt, liegt hinter »; Hinweise der Apps kommen als Mitteilung. |
| **App-Umschalter** | Alt+Tab zeigt die Apps als Symbole in einer Glasleiste, Alt+^ wechselt zwischen den Fenstern einer App, Q beendet die gewählte App. |
| **Batterie und Stromsparmodus** | Prozent neben dem Batteriesymbol, Batteriemenü mit Restzeit und Stromsparmodus (automatisch mit Batterie, immer oder aus): weniger Bilder pro Sekunde für Animationen und Glas. |
| **Mitteilungszentrale** | Klick auf die Uhr: die Mitteilungen dieser Sitzung als Glaskarten und ein Kalender. |
| **Aktive Ecken, Downloads-Stapel, Töne** | Aktionen in den Bildschirmecken (unten rechts: Schreibtisch), Downloads als Stapel über dem Dock-Symbol und eigene Oberflächentöne für Lautstärke, Bildschirmfoto und Dock. |
| **Updates** | QuasarOS sucht alle 30 Minuten und nach dem Aufwachen nach neuen Versionen. |

## Neu in 2.0

| | |
|---|---|
| **Dynamic Island oder MacBook-Notch** | Schwarz, oben in der Mitte, mit Feder-Animationen: Musik mit Cover und Steuerung, Lautstärke und Helligkeit, Laden, Audiogeräte, Bildschirmfotos, Kopieren in „Dateien“, Timer und Stoppuhr, Mikrofon- und Kamera-Punkte, Caps Lock, Fokus und Windows-Benachrichtigungen (dazu Banner oben rechts). Stil und jede Anzeige sind einzeln einstellbar. |
| **Quasar Intelligence** | Lokal mit dem Modell Quasar-1.0 über Ollama: ein Assistent wie Siri in iOS 27 (zweimal Strg oder das Logo in der Menüleiste), der aus der Dynamic Island wächst und seine Antworten vorliest (natürlich mit Qwen3-TTS oder schnell mit Piper), Schreibwerkzeuge für markierten Text in jeder App (Strg+Alt+W), „Quasar fragen“ in Spotlight, Zusammenfassungen in Quick Look und von mehreren Benachrichtigungen. Nichts geht ins Internet. |
| **In Aufnahmen sichtbar** | QuasarOS erscheint jetzt in OBS, Snipping Tool, Xbox Game Bar und beim Bildschirm teilen. Das Glas spiegelt sich trotzdem nicht selbst. |
| **Animationen** | Genie beim Minimieren ins Dock und zurück, Zoom aus dem Dock beim App-Start, „Schreibtisch zeigen“ mit Win+D, Feder-Animationen für Menüs, Spotlight und Kontrollzentrum, Zeiger durch Schütteln finden. |
| **Dock** | Vergrößerung unter dem Zeiger (einstellbar), Icons ohne Platte in voller Größe, Icons zum Entfernen herausziehen (mit Puff-Wolke), Icons rutschen beim Hinzufügen und Entfernen. |
| **Dateien** | Quick Look mit der Leertaste, Zusammenfassen von Textdateien, weiches Scrollen mit Gummiband, 14 Fehler behoben. |
| **Sechs Sprachen** | Englisch (Standard), Deutsch, Russisch, Chinesisch, Hindi und Arabisch (von rechts nach links). |
| **Updates** | QuasarOS sucht nach neuen Versionen und zeigt „There is a new QuasarOS version available“. „Aktualisieren“ lädt, prüft die Prüfsumme und installiert. |
| **Stabiler** | Über 40 Fehler aus einer Code-Prüfung behoben, unter anderem: sichere Sicherungsdatei, Neustart nach einem Grafiktreiber-Absturz oder einer neuen Auflösung, Notausgang auch bei einem Hänger. |

## Installieren

1. **[QuasarOS-Windows-x64.zip](https://github.com/eronbubi/QuasarOS/releases/latest/download/QuasarOS-Windows-x64.zip)**
   aus dem [neuesten Release](https://github.com/eronbubi/QuasarOS/releases/latest) herunterladen.
2. Entpacken, am besten nach `%LOCALAPPDATA%\Programs`. Dort entsteht der Ordner `QuasarOS`.
3. `QuasarOS.exe` doppelklicken. Fertig.

> [!NOTE]
> Die exe ist nicht signiert. Windows SmartScreen kann deshalb warnen: „Weitere Informationen“ und dann
> „Trotzdem ausführen“. Die SHA-256-Prüfsumme steht im Release in `SHA256SUMS.txt`.

> [!TIP]
> **Beenden geht immer mit Strg+Alt+Shift+Q.** Windows sieht danach wieder genau so aus wie vorher.
> Mit Windows starten: QuasarOS-Einstellungen > Allgemein > „Bei der Anmeldung starten“.

### Mit Claude einrichten

Du nutzt [Claude Code](https://claude.com/claude-code)? Dann kopiere diesen Prompt hinein, und Claude
richtet QuasarOS für dich ein:

```text
Richte QuasarOS auf diesem Windows-11-PC ein. Nutze nur das offizielle Repository
https://github.com/eronbubi/QuasarOS als Quelle.

1. Lade aus dem neuesten Release (https://github.com/eronbubi/QuasarOS/releases/latest)
   die Dateien QuasarOS-Windows-x64.zip und SHA256SUMS.txt herunter.
2. Prüfe die SHA-256-Prüfsumme des Zips gegen SHA256SUMS.txt. Stimmt sie nicht,
   brich ab und sag mir Bescheid.
3. Läuft QuasarOS schon, frag mich, ob du es beenden darfst (Strg+Alt+Shift+Q).
4. Entpacke das Zip nach %LOCALAPPDATA%\Programs\QuasarOS, sodass QuasarOS.exe,
   QuasarFiles.exe und der Ordner voice direkt in diesem Ordner liegen. Ersetze dabei nur
   die Dateien aus dem Zip.
5. Lege im Startmenü eine Verknüpfung "QuasarOS" auf QuasarOS.exe an.
6. Starte QuasarOS.exe. Fragt Windows SmartScreen nach, erkläre mir, dass die exe nicht
   signiert ist, und lass mich selbst entscheiden.
7. Erkläre mir zum Schluss in drei Sätzen: Beenden mit Strg+Alt+Shift+Q, Einstellungen
   über das Logo-Menü oben links, Autostart unter Einstellungen > Allgemein.

Ändere ohne meine Zustimmung keine weiteren Windows-Einstellungen (Autostart,
Sperrbildschirm) und schalte keine Sicherheitsfunktionen aus.
```

<details>
<summary><b>Prompt: auf die neueste Version aktualisieren</b></summary>

<br>

```text
Aktualisiere QuasarOS auf diesem PC auf die neueste Version. Nutze nur das offizielle
Repository https://github.com/eronbubi/QuasarOS als Quelle.

1. Finde heraus, wo QuasarOS installiert ist: Pfad des laufenden Prozesses QuasarOS.exe,
   sonst die Aufgabe "QuasarOS" in der Aufgabenplanung, die Startmenü-Verknüpfung oder
   %LOCALAPPDATA%\Programs\QuasarOS. Zeig mir den Ordner und die installierte Version
   (Dateiversion von QuasarOS.exe), bevor du etwas änderst.
2. Lade aus dem neuesten Release (https://github.com/eronbubi/QuasarOS/releases/latest)
   QuasarOS-Windows-x64.zip und SHA256SUMS.txt in einen leeren Ordner und prüfe die
   SHA-256-Prüfsumme. Stimmt sie nicht, brich ab und sag mir Bescheid.
3. Läuft QuasarOS, bitte mich, es mit Strg+Alt+Shift+Q zu beenden, und warte, bis der
   Prozess weg ist. Beende QuasarOS nicht selbst mit Gewalt.
4. Ersetze im Installationsordner nur die Dateien aus dem Zip (QuasarOS.exe,
   QuasarFiles.exe, den Ordner voice, LIESMICH.txt, LICENSE.txt). Lass den Datenordner
   %LOCALAPPDATA%\QuasarOS mit meinen Einstellungen unverändert.
5. Starte QuasarOS.exe aus dem Installationsordner und zeig mir die neue Version.
6. Sag mir zum Schluss: Beim ersten Start fragt QuasarOS oben rechts, ob es Quasar
   Intelligence einrichten soll. Das lädt je nach PC 2 bis 10 GB und passiert nur,
   wenn ich selbst auf "Set up" klicke.

Ändere ohne meine Zustimmung keine weiteren Windows-Einstellungen und schalte keine
Sicherheitsfunktionen aus.
```

</details>

<details>
<summary><b>Prompt: aus dem Quellcode bauen</b></summary>

<br>

```text
Baue QuasarOS aus dem Quellcode von https://github.com/eronbubi/QuasarOS.

1. Prüfe, ob git, die Visual Studio 2022 Build Tools (C++ mit Windows SDK) und Rust
   (stable, MSVC) installiert sind. Fehlt etwas, sag mir was und frag, bevor du
   etwas installierst.
2. Klone das Repository in einen Ordner meiner Wahl (frag mich) und führe dort
   build.cmd aus.
3. Starte danach build\QuasarOS.exe und erkläre mir kurz, wie ich es mit
   Strg+Alt+Shift+Q wieder beende.

Halte dich an die Lizenz in LICENSE: nichts am Code ändern und nichts neu veröffentlichen.
```

</details>

## Highlights

<table>
<tr>
<td width="50%" valign="top">

### Liquid Glass
Eigener Direct3D-11-Shader mit Lichtbrechung am Rand, Farbtrennung, Glanzkante und Fresnel.
Live auf Dock, Menüleiste, Menüs, Spotlight und Kontrollzentrum, alle Regler in den Einstellungen.

</td>
<td width="50%" valign="top">

### Menüleiste und Dock
Logo-Menü, Name und Menüs der aktiven App, WLAN, Akku, Spotlight, Kontrollzentrum und Uhr.
Dock mit angehefteten und laufenden Apps, Hüpfen beim Start, Punkten, Tooltips und Rechtsklick-Menü.

</td>
</tr>
<tr>
<td valign="top">

### Ampeln statt `– □ ×`
Klassische Titelleisten bekommen eine Mac-Leiste. Apps mit eigener Titelleiste (Explorer, Chrome,
Brave, VS Code, ...) behalten ihr Layout, nur ihre Knöpfe werden zu Ampeln in der Farbe der Leiste.

</td>
<td valign="top">

### Dateien, ein Finder in Rust
Schneller eigener Dateimanager: Mac-Ordner und -Dateisymbole, Vorschauen, Liste und Symbole,
Suchen, Umbenennen, Drag & Drop, Papierkorb mit Rückgängig. Explorer-Fenster öffnen sich hier.

</td>
</tr>
<tr>
<td valign="top">

### Spotlight, Apps, Mission Control
Alt+Leertaste sucht Apps, Dateien, Einstellungen und rechnet. Die Win-Taste öffnet das App-Raster,
Win+Tab zeigt alle Fenster als Live-Vorschau.

</td>
<td valign="top">

### Startbildschirm
„Booting QuasarOS 1.0“ als Glasröhren-Schreibschrift, die sich ins Bild schreibt, während Windows
hochfährt. Danach blendet er weich in den fertigen Schreibtisch über.

</td>
</tr>
</table>

## So sieht es aus

<img src="docs/assistant.png" alt="Quasar-Assistent: schwarze Blase mit weinrotem Lichtstreifen, Eingabefeld und Antwort" width="100%">
<p align="center"><sub>Der Quasar-Assistent wächst aus der Dynamic Island. Die Antwort kommt lokal von Quasar-1.0 (hier
unverändert übernommen) und wird vorgelesen.</sub></p>

<table>
<tr>
<td width="50%"><img src="docs/settings.png" alt="QuasarOS-Einstellungen"></td>
<td width="50%"><img src="docs/files.png" alt="Dateimanager Dateien"></td>
</tr>
<tr>
<td align="center"><b>QuasarOS-Einstellungen</b><br><sub>Im Stil der macOS-Systemeinstellungen, jede Änderung gilt sofort</sub></td>
<td align="center"><b>Dateien</b><br><sub>Eigener Dateimanager in Rust mit Mac-Symbolen</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/markup.jpg" alt="Markieren: Pfeil, Rahmen, Ellipse und Text auf einem Bildschirmfoto"></td>
<td width="50%"><img src="docs/shortcuts.jpg" alt="Kurzbefehle: Arbeitsbeginn mit vier Aktionen"></td>
</tr>
<tr>
<td align="center"><b>Markieren</b><br><sub>Neu in 3.1: Bildschirmfotos und Bilder beschriften, verpixeln, zuschneiden</sub></td>
<td align="center"><b>Kurzbefehle</b><br><sub>Neu in 3.1: mehrere Schritte auf einmal, auch jeden Tag zur gleichen Zeit</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/clock.jpg" alt="Uhr: Weltuhr mit sechs Städten"></td>
<td width="50%"><img src="docs/spotlight-convert.jpg" alt="Spotlight rechnet 100 km/h in mph um"></td>
</tr>
<tr>
<td align="center"><b>Uhr</b><br><sub>Neu in 3.1: Weltuhr, Wecker, Stoppuhr und Timer</sub></td>
<td align="center"><b>Umrechnen in Spotlight</b><br><sub>Neu in 3.1: Einheiten ohne Internet, Eingabetaste kopiert</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/spotlight-actions.jpg" alt="Spotlight legt einen Termin am Freitag um 14 Uhr an"></td>
<td width="50%"><img src="docs/island-timer.jpg" alt="Der Timer der Uhr läuft in der Dynamic Island"></td>
</tr>
<tr>
<td align="center"><b>Aktionen in Spotlight</b><br><sub>Neu in 3.1: Notizen, Erinnerungen, Termine, Timer und Wecker per Eingabetaste</sub></td>
<td align="center"><b>Timer in der Dynamic Island</b><br><sub>Neu in 3.1: Timer und Stoppuhr laufen sichtbar mit</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/calendar-quick-event.jpg" alt="Kalender mit einem schnellen Termin aus einem Satz"></td>
<td width="50%"><img src="docs/calculator-programmer.jpg" alt="Der Rechner im Modus Programmierer mit Bit-Raster"></td>
</tr>
<tr>
<td align="center"><b>Kalender</b><br><sub>Neu in 3.1: schneller Termin aus einem Satz, Termine per Maus verschieben</sub></td>
<td align="center"><b>Rechner für Programmierer</b><br><sub>Neu in 3.1: Hex, Dezimal, Oktal, Bit-Operationen, 64-Bit-Raster</sub></td>
</tr>
</table>

<img src="docs/boot-screen.jpg" alt="Startbildschirm mit gezeichneter Stadt" width="100%">
<p align="center"><sub>Der Startbildschirm. Ohne eigenes Foto zeichnet QuasarOS eine Stadt bei Nacht; mit
<code>boot-background.jpg</code> im Datenordner wird stattdessen das eigene Foto verwendet.</sub></p>

## Alle Funktionen

<details>
<summary><b>Funktionen im Detail</b></summary>

<br>

| Bereich | Was QuasarOS macht |
|---|---|
| Liquid Glass | Eigener GPU-Shader (Direct3D 11): Lichtbrechung am Rand, Farbtrennung, Glanzkante, Fresnel. Varianten „klar" (Dock, Knöpfe) und „regular" (Menüs, Spotlight). |
| Menüleiste | Logo-Menü (Über diesen PC, Systemeinstellungen, Ruhezustand, Neustart, Ausschalten, Sperren, Abmelden), Name der aktiven App, echte App-Menüs (wenn das Programm eine klassische Menüleiste hat), sonst Ablage/Bearbeiten/Darstellung/Fenster/Hilfe. Rechts: WLAN, Akku, Spotlight, Kontrollzentrum, Quasar Intelligence, Uhr. Schrift wechselt hell/dunkel je nach Hintergrund. |
| Dock | Angeheftete Apps (beim ersten Start aus der Windows-Taskleiste übernommen), laufende Apps mit Punkt, Hüpfen beim Start, Glas-Tooltips, Rechtsklick-Menü (Fenster, Im Dock behalten, Beenden), Apps, Downloads, Papierkorb. |
| Titelleisten | Über normale Windows-Titelleisten wird eine Mac-Leiste gelegt: rote, gelbe und grüne Knöpfe links, Titel in der Mitte. Ziehen, Doppelklick (Zoomen) und Rechtsklick (Systemmenü) funktionieren. Apps mit eigener Titelleiste (Explorer, Chrome, Edge, Brave, Claude, VS Code, Einstellungen, …) behalten ihr Layout; nur ihre Knöpfe `– □ ×` werden durch Ampeln in der Farbe der Titelleiste ersetzt. Die Knöpfe findet QuasarOS über UI Automation. |
| Dateien | Eigener Dateimanager (Rust, `QuasarFiles.exe`): Aufbau wie der Windows-Explorer (Pfadleiste, Befehlsleiste, Navigationsbereich, Detailliste, Statusleiste), Farben und Symbole wie im macOS-Finder. Ordner als blaue Mac-Ordner (Schreibtisch, Downloads usw. mit Symbol), Dateien als weisse Seiten mit Typ-Etikett und App-Symbol, Bildvorschauen, Laufwerke mit Füllstand. Liste und Symbole, Sortieren, Suchen (Filter und Enter für Unterordner), Umbenennen direkt im Namen, Kopieren/Ausschneiden/Einsetzen, Papierkorb mit Rückgängig, Drag & Drop, Öffnen mit, Informationen, Windows-Kontextmenü unter „Weitere Optionen“. Dock, Downloads, Schreibtisch-Ordner und neue Explorer-Fenster öffnen sich in „Dateien“ (abschaltbar). |
| Schreibtisch | Rechtsklick auf den Schreibtisch öffnet ein macOS-Menü: Neuer Ordner (an der Klickstelle, gleich zum Umbenennen), Informationen, Objekt einsetzen, Hintergrundbild ändern, Sortieren nach, Aufräumen, Aufräumen nach, Darstellungsoptionen. Auf Symbolen: Öffnen, Öffnen mit, In den Papierkorb legen, Informationen, Umbenennen, Duplizieren, Alias erzeugen, Kopieren, Weitere Optionen (Windows-Menü). Alt+Rechtsklick zeigt immer das Windows-Menü. |
| Spotlight | Alt+Leertaste: Apps, Dateien (Schreibtisch, Dokumente, Downloads, Bilder, Musik, Videos), Systemeinstellungen, Rechner, Websuche. |
| Apps | Win-Taste: App-Raster über unscharfem Desktop mit Suche und Seiten. |
| Mission Control | Win+Tab: alle Fenster als Live-Vorschau nebeneinander. |
| Kontrollzentrum | WLAN/Ethernet, Bluetooth, Fokus, Hell/Dunkel, Bildschirmhelligkeit (DDC/CI, wenn der Monitor es kann), Lautstärke, „Wird gespielt" mit Zurück/Play/Weiter. |
| Bildschirmfotos | Win+Shift+3 (ganzer Bildschirm), Win+Shift+4 (Bereich). Dateien landen auf dem Schreibtisch („Bildschirmfoto … um …"). |
| Aussehen | Mac-Mauszeiger (nur für die Sitzung), eigenes Hintergrundbild im macOS-27-Stil, optional Sperrbildschirm-Bild. |
| Dynamic Island | Schwarze Form oben in der Mitte, wahlweise als neue Insel (iPhone 18 Pro), als alte, breitere Insel (iPhone 14 bis 17 Pro) oder als MacBook-Notch. Sie verformt sich mit Federanimation: Musik (Cover und Pegel, gross mit Titel, Fortschritt, Zurück/Play/Weiter), Lautstärke (die Lautstärketasten zeigen den Pegel hier statt im Windows-Fenster), Helligkeit, Laden, neues Audiogerät, Bildschirmfoto (dazu Vorschau unten rechts), Kopieren in „Dateien“, Timer und Stoppuhr, Mikrofon/Kamera in Benutzung, Feststelltaste, Fokus, Windows-Mitteilungen (auch als Banner oben rechts). Klick öffnet die grosse Ansicht, Esc oder ein Klick daneben schliesst sie. Alles einzeln abschaltbar unter Einstellungen → Dynamic Island. |
| Quasar Intelligence | Wie Apple Intelligence, aber komplett lokal über [Ollama](https://ollama.com) mit dem Modell `hf.co/Convergent-ch/Quasar-1.0` (0.8B, etwa 800 MB). **Schreibwerkzeuge** (Strg+Alt+W auf markiertem Text in jeder App): Korrekturlesen, Umschreiben, Freundlich, Professionell, Prägnant, Zusammenfassung, Kernpunkte, Liste, Tabelle oder eine eigene Anweisung; „Ersetzen“ setzt das Ergebnis an die Stelle der Markierung, die Zwischenablage bleibt erhalten. **Assistent** (Strg zweimal drücken oder das Logo in der Menüleiste): Die Dynamic Island wächst zu einer schwarzen Blase mit Liquid-Glass-Rand: oben ein weinroter und weisser Lichtstreifen (hört zu, denkt nach, spricht), darunter das Eingabefeld; die Antwort erscheint in derselben Blase, die dafür nach unten wächst. Öffnet Apps, stellt Timer, schaltet Hell/Dunkel und die Lautstärke und liest Antworten vor, natürlich mit Qwen3-TTS oder schnell mit Piper (siehe [Stimme](#stimme-voice)). **Spotlight**: „Quasar fragen“ bei Fragen oder mit Tab, die Antwort erscheint direkt im Panel. Antwortet in der Sprache des Textes. |

</details>

## Aus dem Quellcode bauen

Voraussetzung: Visual Studio 2022 Build Tools mit C++ und Windows 10/11 SDK, für „Dateien“ zusätzlich
Rust (stable, MSVC). `build.cmd` baut beides; ohne `cargo` entsteht nur `QuasarOS.exe`.

```bat
git clone https://github.com/eronbubi/QuasarOS.git
cd QuasarOS
build.cmd
build\QuasarOS.exe
```

Ergebnis: `build\QuasarOS.exe` und `build\QuasarFiles.exe`, je eine Datei ohne Laufzeit-Abhängigkeiten.
`release.cmd` baut das Release-Paket (`build\release\QuasarOS-Windows-x64.zip` mit Prüfsumme).
`QuasarFiles.exe [Ordner oder Datei]` startet den Dateimanager auch allein (ohne Argument: „Dieser PC“).

Daten liegen in `%LOCALAPPDATA%\QuasarOS`. Liegt eine Datei `portable.flag` neben der exe, nutzt QuasarOS
stattdessen den Ordner `data` neben der exe.

## Tastenkürzel

| Taste | Aktion |
|---|---|
| Win (allein) | Apps |
| Alt+Leertaste | Spotlight |
| Win+Tab | Mission Control |
| Win+Shift+3 / Win+Shift+4 | Bildschirmfoto ganz / Bereich |
| Alt+Rechtsklick auf den Schreibtisch | Windows-Kontextmenü statt Mac-Menü |
| Strg+Alt+Shift+Q | QuasarOS sofort beenden (Notausgang, funktioniert immer) |
| Win+D | Schreibtisch zeigen (Fenster fliegen zum Rand) |
| Maus schütteln | Zeiger kurz vergrößern |
| Leertaste (Explorer, Schreibtisch) | Quick Look |
| Strg+Win+Leertaste | Emoji-Auswahl |
| Strg+Alt+W | Quasar Intelligence: Schreibwerkzeuge für den markierten Text |
| Strg zweimal drücken | Quasar-Assistent (nicht in Vollbild-Apps und Spielen) |
| Strg zweimal drücken und halten | Mit Quasar sprechen (loslassen schickt die Frage ab) |
| Alt+Tab / Alt+^ | Apps wechseln / Fenster einer App wechseln (im Umschalter: Q beendet die App, Esc bricht ab) |
| Alt+Klick auf den grünen Knopf | Fenster vergrößern wie unter Windows statt Vollbild |
| Tab in Spotlight | Quasar fragen |

<details>
<summary><b>Tastenkürzel in „Dateien“</b></summary>

<br>

| Taste | Aktion |
|---|---|
| Enter / Doppelklick | Öffnen |
| Rücktaste, Alt+Links / Alt+Rechts | Zurück / Vor |
| Alt+Oben | Übergeordneter Ordner |
| F2 oder langsamer zweiter Klick | Umbenennen |
| Entf / Shift+Entf | Papierkorb / endgültig löschen (mit Rückfrage) |
| Strg+C / X / V | Kopieren / Ausschneiden / Einsetzen |
| Strg+Shift+N | Neuer Ordner |
| Strg+F, Strg+L | Suchen, Pfad eingeben |
| Strg+1 / Strg+2 | Symbole / Liste |
| Strg+N, Strg+W | Neues Fenster, Fenster schließen |
| Alt+Enter | Informationen |

</details>

## Einstellungen

„QuasarOS-Einstellungen“ öffnet sich über das Logo-Menü, den Rechtsklick auf den Schreibtisch, das
Tray-Symbol oder `QuasarOS.exe --settings`. Die App erscheint im Dock und in Alt+Tab.

| Seite | Inhalt |
|---|---|
| Allgemein | Version, Windows-Version, Gerätename, Bei der Anmeldung starten (Aufgabe „QuasarOS“ in der Aufgabenplanung, startet ohne die Windows-Verzögerung für Autostart-Programme; Ersatz: Run-Eintrag), Win-Taste öffnet Apps, Updates, Toneffekte der Oberfläche, QuasarOS-Account, Sichern und Wiederherstellen, Einrichtungsassistent, QuasarOS beenden |
| Erscheinungsbild | Hell/Dunkel, Akzentfarbe (8 macOS-Farben), Mac-Titelleisten, grüner Knopf als Vollbild, Mac-App-Umschalter, Mac-Mauszeiger, in Bildschirmfotos und Aufnahmen zeigen |
| Liquid Glass | Alle Glas-Regler, wirken live auf Dock, Menüs und Kontrollzentrum; Fenster hinter dem Glas zeigen; Standard wiederherstellen |
| Schreibtisch & Dock | Mac-Schreibtisch, Stapel verwenden, Widgets bearbeiten, Mac-Rechtsklickmenü, Symbolgröße und Symbole ein/aus (nur mit den Windows-Symbolen), Hüpfen beim Öffnen, Punkte unter offenen Apps, Downloads als Stapel, Aktive Ecken |
| Menüleiste | Uhr mit Wochentag, Datum, Sekunden; Symbole von Apps; Batterie in Prozent; Stromsparmodus |
| Hintergrundbild | Eines der sieben QuasarOS-Bilder (auch dynamisch nach Tageszeit) oder eigenes Windows-Bild |
| Sperrbildschirm | QuasarOS-Bild auf dem Sperrbildschirm (aus, wenn vorher Windows-Blickpunkt lief). Danach einmal mit Win+L sperren: Windows legt seine Kopie für den Bildschirm vor der Anmeldung erst an, wenn der Sperrbildschirm einmal angezeigt wurde. |
| Tastatur | Übersicht aller Kurzbefehle, Quick Look im Explorer, Emojis mit Strg+Win+Leertaste |
| Quasar Intelligence | Ein/aus, Modell (installierte Ollama-Modelle zur Auswahl), Ollama-Status, „Modell laden“ mit Fortschritt, Stimme (vorlesen ein/aus, Art: natürlich oder schnell, Sprecher, Status), Spracheingabe (Status, einrichten), Strg zweimal für den Assistenten |

Läuft QuasarOS nicht, speichert `--settings` nur die Einstellungen; sie gelten beim nächsten Start.

## Stimme (Voice)

Es gibt zwei Stimmen, wählbar unter Einstellungen → Quasar Intelligence → Stimme → Art:

| Art | Programm | Läuft auf | Tempo | Klang |
|---|---|---|---|---|
| **Natürlich** | [Qwen3-TTS](https://huggingface.co/Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice) (1.7B oder 0.6B) | NVIDIA-Grafikkarte | erster Satz nach einigen Sekunden | sehr natürlich, 9 Sprecher |
| **Schnell** | [Piper](https://github.com/rhasspy/piper) (MIT) mit den Stimmen Thorsten (Deutsch, CC0) und Norman (Englisch, Public Domain) | Prozessor | erster Satz nach etwa 1 Sekunde | klar, etwas technischer |

Hat die gewählte Art keine Stimme für eine Sprache, übernimmt die andere (zum Beispiel Englisch mit Qwen3-TTS,
wenn Piper nur die deutsche Stimme hat).

**Automatisch:** Beim ersten Start einer neuen Version fragt QuasarOS oben rechts einmal, ob es Quasar
Intelligence einrichten soll (oder später: Einstellungen → Quasar Intelligence → „Alles einrichten“). Ein Klick
installiert, was fehlt: Ollama (ohne Dialoge), das Modell Quasar-1.0, die schnelle Stimme (Piper, etwa 200 MB,
auf jedem PC) und, wenn die Grafikkarte reicht, die natürliche Stimme. Die natürliche Stimme bekommt ein
eigenes Python über [uv](https://github.com/astral-sh/uv), dazu PyTorch und `qwen-tts`. Die Grösse passt sich
dem PC an: mit einer NVIDIA-Grafikkarte ab 6 GB Grafikspeicher und 16 GB RAM das Modell 1.7B, ab 4 GB und 12 GB
RAM das kleinere 0.6B (etwa 2.5 GB statt 4.5 GB). Ohne passende NVIDIA-Karte bekommt der PC nur die schnelle
Stimme, sie ist dann auch die gewählte.

**Von Hand:** Der Assistent liest seine Antworten mit [Qwen3-TTS](https://huggingface.co/Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice)
vor, ganz auf diesem PC. Dafür braucht es ein Python mit dem Paket `qwen-tts`:

```powershell
powershell -ExecutionPolicy Bypass -File .\voice\setup-voice.ps1
```

Im entpackten QuasarOS-Ordner ausführen (das Skript liegt dort im Ordner `voice`). Es legt
`%LOCALAPPDATA%\QuasarOS\voice-env` an und installiert PyTorch und `qwen-tts`. Das Modell (etwa 4 GB) lädt
Hugging Face beim ersten Sprechen. Ein schon vorhandenes Python lässt sich in `settings.ini` mit
`voicePython=C:\…\python.exe` eintragen, ein anderes Modell mit `voiceModel=Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice`.

**Schnelle Stimme von Hand:** `powershell -ExecutionPolicy Bypass -File .\voice\setup-ai.ps1 -Part piper -PiperDir <QuasarOS-Datenordner>\piper`.
Weitere Piper-Stimmen (Dateien `*.onnx` und `*.onnx.json` aus [rhasspy/piper-voices](https://huggingface.co/rhasspy/piper-voices))
kommen in den Ordner `piper\voices`; der Dateiname beginnt mit dem Sprachkürzel (`de_`, `en_`, `fr_` …). Es braucht
Stimmen im älteren Format (ohne „Requires Piper 1.5“ in der Model Card), weil Piper für Windows nur bis
Version 2023.11.14-2 als Programm erschienen ist.

* Der Sprach-Prozess startet beim Öffnen des Assistenten, spricht über stdin/stdout mit QuasarOS (kein
  Netzwerk-Port) und beendet sich nach 5 Minuten ohne Antwort, damit der Speicher wieder frei ist.
* Der erste Satz einer Antwort wird allein erzeugt und spielt sofort; der Rest entsteht währenddessen.
  Emojis, Symbole und Markdown werden nicht vorgelesen.
* Gemessen mit Ryzen 7 5700G und RTX 3060 Ti: Piper braucht für einen Satz von 4 Sekunden unter
  1 Sekunde; Qwen3-TTS 1.7B etwa 1.4-mal so lange, wie der Satz dauert, plus etwa 15 Sekunden zum Laden.
* Sprachen der natürlichen Stimme: Englisch, Deutsch, Chinesisch, Japanisch, Koreanisch, Russisch,
  Französisch, Spanisch, Italienisch, Portugiesisch. Hindi und Arabisch werden nicht vorgelesen.
* Ausschalten: Lautsprecher-Symbol im Eingabefeld des Assistenten oder Einstellungen → Quasar Intelligence.

### Spracheingabe

Das Mikrofon im Eingabefeld des Assistenten (oder zweimal Strg drücken und halten) nimmt auf, bis du eine
kurze Pause machst oder loslässt. [whisper.cpp](https://github.com/ggml-org/whisper.cpp) (MIT) macht daraus
Text, mit dem mehrsprachigen Modell Whisper small (`ggml-small-q5_1.bin`, MIT, etwa 180 MB) auf dem Prozessor.
Die Aufnahme liegt nur kurz als Datei im Temp-Ordner und wird gleich nach dem Erkennen gelöscht.

Eingerichtet wird sie mit „Alles einrichten“ oder unter Einstellungen → Quasar Intelligence → Spracheingabe;
von Hand: `powershell -ExecutionPolicy Bypass -File .\voice\setup-ai.ps1 -Part whisper -WhisperDir <QuasarOS-Datenordner>\whisper`.
Das Skript prüft beide Downloads mit SHA-256. Ein anderer Ordner mit `whisper-cli.exe` und dem Modell lässt
sich in `settings.ini` mit `whisperDir=` eintragen.

## Sicherheit und Beenden

* Beenden über das Logo-Menü („QuasarOS beenden“), über **Strg+Alt+Shift+Q** oder über das Tray-Symbol.
* Vor jeder Änderung an Windows wird der alte Zustand in `backup.ini` gespeichert: Taskleisten-Modus,
  reservierter Bildschirmbereich, Hintergrundbild, Mauszeiger und, falls aktiviert, das Sperrbildschirm-Bild.
* Ein zweiter Prozess (Watchdog) stellt alles wieder her, falls QuasarOS abstürzt oder hart beendet wird.
  Findet QuasarOS beim Start noch ein `backup.ini` von einem früheren Absturz, stellt es zuerst wieder her.
* Es werden keine Systemdateien verändert und kein Code in fremde Programme geladen.
* Beim Abmelden oder Herunterfahren kommen Taskleiste, Bildschirmbereich und Mauszeiger zurück.
  Ist „Bei der Anmeldung starten“ an, bleiben Hintergrund- und Sperrbildschirm-Bild im Mac-Look, damit
  schon vor dem Start von QuasarOS alles passt. Beim normalen Beenden kommt immer alles zurück.

## Grenzen

* **Sperrbildschirm und Anmeldung** laufen auf einem geschützten Windows-Desktop. Dort darf keine App
  zeichnen. Änderbar ist nur das Bild; Uhr, Schrift und Passwortfeld bleiben von Windows.
* **Boot-Logo** bleibt das Windows-Logo.
* **Apps mit eigener Titelleiste** bekommen die Ampeln an der Stelle ihrer Windows-Knöpfe (rechts oben),
  weil links ihre eigenen Inhalte liegen (Tabs, Menüs). Apps, die ihre Knöpfe nicht über UI Automation
  melden oder sie in Webinhalt zeichnen (z. B. Discord), behalten ihre eigenen Knöpfe.
* **Explorer-Farben**: Das Innere fremder Fenster (Explorer-Liste, Seitenleiste) kann ohne Code-Injektion
  nicht umgefärbt werden; QuasarOS lädt keinen Code in fremde Programme.
* **Programme mit Administratorrechten** bekommen keine Mac-Titelleiste (Windows blockiert Eingaben dorthin).
* **Glas in Aufnahmen**: Damit QuasarOS in OBS und Co. sichtbar ist und das Glas sich trotzdem nicht selbst
  spiegelt, holt sich das Glas hinter Menüleiste, Dock und Menüs die Fenster darunter einzeln über
  Windows.Graphics.Capture (bis zu sechs Fenster pro Stelle, dazu der Schreibtisch). Fenster, die sich so nicht
  aufnehmen lassen, fehlen im Glas; wer das ganz abschalten will, nimmt „Fenster hinter dem Glas zeigen“ heraus
  (dann zeigt das Glas dort das Hintergrundbild). „In Bildschirmfotos und Aufnahmen zeigen“ aus macht QuasarOS
  in fremden Aufnahmen unsichtbar; die eigenen Bildschirmfotos mit Win+Shift+3/4 enthalten aber alles.
* **Kopiergeschützte Videos** (z. B. Netflix im Browser) erscheinen hinter dem Glas schwarz.
* **Nur der Hauptbildschirm** bekommt Menüleiste, Dock und den Mac-Schreibtisch.
* **Mac-Schreibtisch**: Die Symbole von Windows sind währenddessen ausgeblendet und kommen beim Beenden (auch
  nach einem Absturz) zurück. Positionen merkt sich QuasarOS pro Name in `desk-positions.ini`, die Widgets in
  `widgets.ini` im Datenordner.
* **Symbol-Stile**: Dunkel, Klar und Getönt sind aus dem einen Bild jeder Windows-App berechnet, nicht von den
  Entwicklern gezeichnet wie bei iOS; Apps mit hellem Symbol auf eigener Platte wirken darum flacher.
* **Widget-Daten**: Erinnerungen, Zähler, Gewohnheiten, Wasser und Countdown liegen in `widgets-data.ini` im
  Datenordner. Die Zitate des Tages sind kurze Sätze gemeinfreier Autoren und nur auf Deutsch und Englisch.
* **QuasarOS-Account**: Synchronisiert wird dateiweise etwa jede Minute und wenige Sekunden nach einer Änderung,
  höchstens 25 MB pro Account. Die Reihenfolge von Listen und Ordnern bleibt pro PC; abonnierte Kalender
  lädt jeder PC selbst. Ein vergessenes Passwort lässt sich nur mit dem Wiederherstellungsschlüssel ersetzen.
* **Stage Manager** legt die wartenden Apps als minimierte Fenster ab; beim Ausschalten kommen alle zurück.
* **Quick Look in Explorer** braucht die Leertaste in der Dateiliste; beim Umbenennen und in Suchfeldern bleibt
  die Leertaste normal.
* Das Glas sieht den Hintergrund etwa ein Bild verzögert (Desktop Duplication), Apple rechnet es direkt im
  Compositor.

## Für Entwickler

<details>
<summary><b>Entwickler-Schalter</b></summary>

<br>

| Schalter | Wirkung |
|---|---|
| `--test` | Keine Änderungen an Windows (Taskleiste, Wallpaper, Zeiger bleiben) |
| `--settings` / `--settings-page <id>` | Nur die Einstellungen (ohne Shell); läuft QuasarOS schon, öffnen sie sich dort |
| `--snapshot <png> --snapshot-delay <s> --exit-after-snapshot` | Selbsttest-Bildschirmfoto inklusive QuasarOS-Ebenen |
| `--open spotlight\|apps\|mission\|control\|menu<N>\|settings[:id]\|deskmenu[:x,y]` | Öffnet eine Ansicht automatisch (Selbsttest) |
| `--set name=wert` | Überschreibt einen Glas-Parameter |
| `--no-exclude` | Ebenen nicht vom Bildschirm-Capture ausschließen (Diagnose) |
| `--hello-test <s>` | Zeigt den Startbildschirm für s Sekunden |
| `--hello-png <datei>` | Speichert den fertigen Startbildschirm als Bild |
| `--hello-font <name>`, `--hello-skew <grad>`, `--hello-look <röhre> <milchig> <höhe>` | Schrift, Neigung und Glas des Startbildschirms ausprobieren |
| `--island-demo <a,b,…>` | Nur die Dynamic Island mit Beispieldaten (sichtbar, ohne Shell): `island`/`notch`, `music`, `volume`, `timer`, `notify`, `expanded`, … (Liste in `island.cpp`); `live` liest echte Quellen. Unsichtbar testen: `--headless "island notch,music,expanded; shot a.png" <ordner>` |
| `--ai-demo rules\|keytest\|lang\|status\|pull\|bench\|summarize "<text>"` | Quasar Intelligence ohne Fenster prüfen, Ergebnisse im Log |
| `--headless "writing <text>; writing-run professional; ai-wait 30; shot a.png" <ordner>` | Quasar Intelligence offscreen: `writing`, `writing-run <aktion>`, `assistant <frage>`, `assistant-open`, `assistant-close`, `ai-wait <s>`, `voice-render <datei.wav>\|<sprache>\|<text>` (die eingestellte Stimme in eine Datei, nichts wird abgespielt), `voice-play <datei.wav>` (spielt eine WAV-Datei über die normale Wiedergabe) |

`tools\snap.ps1` startet einen Selbsttest und schneidet einen Bildausschnitt zu. `tools\shotfiles.ps1`
öffnet „Dateien“ kurz und speichert ein Bildschirmfoto davon.

</details>

## Lizenz

QuasarOS ist **nicht Open Source**. Der Quellcode ist öffentlich, damit man ihn ansehen, bauen und nutzen
kann. Es gilt die [QuasarOS License](LICENSE):

| Erlaubt | Nicht erlaubt |
|---|---|
| QuasarOS kostenlos nutzen, auf beliebig vielen eigenen Geräten | Code, Grafiken oder Doku verändern |
| Aus dem unveränderten Quellcode selbst bauen | Abgeleitete Werke erstellen oder Code in andere Projekte übernehmen |
| Unveränderte Kopien kostenlos weitergeben, mit Lizenzdatei | Veränderte Versionen veröffentlichen |
| | Unter anderem Namen veröffentlichen oder als eigenes Werk ausgeben |
| | Verkaufen, vermieten oder in bezahlten Produkten anbieten |

Für alles darüber hinaus braucht es eine schriftliche Erlaubnis des Rechteinhabers.

## Hinweise

* QuasarOS ist ein unabhängiges Projekt und steht in keiner Verbindung zu Apple oder Microsoft.
  macOS ist eine Marke von Apple Inc., Windows eine Marke von Microsoft.
* Alle Grafiken, Symbole und Hintergründe in QuasarOS sind selbst gezeichnet. Es werden keine Apple-Grafiken
  und nicht die Schrift SF Pro mitgeliefert; ist SF Pro oder Inter installiert, wird sie verwendet, sonst
  Segoe UI Variable.
* Die exe ist nicht signiert, deshalb können SmartScreen und Virenscanner beim ersten Start warnen.
