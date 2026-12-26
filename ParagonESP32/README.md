# Paragon Trainer auf ESP32

Der ESP32 stellt ein lokales WLAN mit einer Weboberfläche bereit und spricht per BLE/FTMS mit dem Horizon Paragon X. Das iPad braucht dafür nur Safari; Bluefy, GitHub Pages und ein Apple-Entwicklerkonto werden nicht benötigt.

## Hardware und Software

- Ein ESP32-Board mit WLAN und BLE, etwa ESP32-WROOM/DevKit, ESP32-S3 oder ESP32-C3. ESP32-S2 und ESP8266 haben kein BLE und sind ungeeignet.
- Arduino-ESP32-Boardpaket **4.0.0** und die Bibliothek **NimBLE-Arduino 2.6.1** von h2zero. Die `WiFi`- und `WebServer`-Bibliotheken gehören zum ESP32-Boardpaket. Für den ersten Versuch das WROOM-Board verwenden.
- USB-Stromversorgung für den ESP32 in Reichweite des Laufbands.

In der Arduino IDE `ParagonESP32.ino` öffnen, unter „Werkzeuge“ für das WROOM-Board **ESP32 Dev Module**, den USB-Port und bei einem 4-MB-Board das Partitionsschema **Huge APP (3 MB No OTA)** wählen. Die NimBLE-Arduino-Bibliothek über den Bibliotheksverwalter installieren. Vor dem Kompilieren `wifi_secrets.example.h` nach `wifi_secrets.h` kopieren und darin ein eigenes `AP_PASSWORD` mit mindestens acht Zeichen setzen. `INITIAL_WIFI_PASSWORD` ist optional; bei leerem Wert lassen sich die Heim-WLAN-Zugangsdaten nach dem Flashen über den ESP32-Zugangspunkt eingeben. Die echte `wifi_secrets.h` bleibt lokal und ist von Git ausgeschlossen. Danach hochladen und den seriellen Monitor mit 115200 Baud öffnen. Dort steht die WLAN-Adresse. Der Kompiliertest nutzte mit dem Standard-Partitionsschema bereits 97 % des App-Speichers; die größere Partition schafft Platz für Korrekturen.

Nach dem Start verbindet sich der ESP32 zuerst mit `rothnet_ext`. Wenn das binnen acht Sekunden nicht gelingt, versucht er `rothnet`. Er zeigt die gewählte SSID und seine LAN-IP im seriellen Monitor und auf der Weboberfläche an. Im selben Heim-WLAN kann das iPad `http://paragon-trainer.local/` oder die angezeigte IP in Safari öffnen. Falls beide Heim-WLANs ausfallen, bleibt der ESP32-Zugangspunkt `ParagonTrainer` unter `http://192.168.4.1/` erreichbar. Dort können die beiden Passwörter bei Bedarf über „WLAN-Passwörter ändern“ im ESP32 gespeichert werden. Das iPad muss bei Verbindung mit dem Zugangspunkt trotz der Meldung „kein Internet“ in diesem WLAN bleiben.

## Nutzung

1. Laufband einschalten und Zwift, Kinomap, atZone oder andere Bluetooth-Verbindungen zum Band trennen.
2. „Laufband suchen“ wählen. Der Sketch sucht nach einem BLE-Gerät mit `Paragon` im Namen und prüft dann den FTMS-Dienst. Er fordert die FTMS-Steuerung an und prüft Tempo, Steigung und Datenmeldungen.
3. Ein Programm auswählen oder im Editor Abschnitte nach Minuten oder Kilometern anlegen. Bis zu acht Programme mit je 16 Abschnitten liegen im nichtflüchtigen NVS-Speicher des ESP32 und sind nach einem Neustart auch auf einem anderen iPad verfügbar. Bereits in der ersten Sketch-Version im iPad-Browser gespeicherte Programme werden beim ersten Öffnen übernommen, solange im ESP32 noch die Standardprogramme stehen.
4. Sicherheitsschlüssel befestigen, auf die seitlichen Trittflächen stellen und „Programm starten“ drücken. Nach drei Sekunden sendet der ESP32 die niedrigste erlaubte Geschwindigkeit und den FTMS-Startbefehl. Sobald das Band Bewegung und Distanz meldet, stellt er die Steigung des ersten Abschnitts ein und erhöht das Tempo über 50 m Einlaufstrecke schrittweise bis zum Zieltempo. Erst danach beginnen Distanz oder Zeit des ersten Programmabschnitts. Bei späteren Tempoänderungen bleiben die Schritte bei höchstens 1 km/h mit 1,5 Sekunden Abstand. Das Paragon X deutet FTMS-Tempo-Befehle als mph und schneidet sie offenbar auf 0,1 mph ab; deshalb rundet der Sketch vor dem Senden auf 0,1 mph. Die Umrechnung wurde aus den gemeldeten Werten 8,8 statt 9,0 und 10,9 statt 11,0 km/h abgeleitet und muss am Band erneut geprüft werden.

Tempo und Steigung auf der Webseite stammen aus den FTMS-Daten des Laufbands. Die angezeigte Strecke und Trainingszeit beginnen nach dem 50-m-Einlaufen und dem Erreichen des Zieltempos gemeinsam bei 0. Während des Einlaufens stehen beide auf 0. Die Zeit basiert auf dem optionalen FTMS-Feld „Elapsed Time“ des Bands; fehlt es, zeigt die Seite nach dem Einlaufen „—“. Beim Stoppen werden Strecke und Zeit für die Trainingsrückmeldung festgehalten. WLAN-Informationen stehen am Seitenende.

Auf dem ESP32 DevKit V1 leuchtet die blaue LED an GPIO 2 bei bestehender Bluetooth-Verbindung zum Laufband. Die rote LED auf diesem Board zeigt fest verdrahtet die Stromversorgung an und kann daher nicht als WLAN-Statusanzeige verwendet werden. Die WLAN-Verbindung ist auf der Webseite zu sehen.

Auf einem iPad mit iPadOS 16 kann diese lokale Startbildschirm-Web-App das automatische Abdunkeln nicht zuverlässig verhindern. Für die Nutzung als Trainingsanzeige am iPad unter „Einstellungen → Anzeige & Helligkeit → Automatische Sperre“ die Option „Nie“ wählen und den Stromsparmodus ausschalten. Nach dem Training kann die frühere Sperrzeit wieder eingestellt werden.

Bei Bluetooth-Abbruch oder ausbleibenden Laufbanddaten wird der Ablauf beendet. Wenn die Webseite zehn Sekunden lang keine Statusabfrage mehr sendet, versucht der ESP32 einen FTMS-Stopp. Ein Bluetooth-Stopp kann bei Funk- oder Gerätefehlern scheitern: Stopptaste und Sicherheitsschlüssel am Band bleiben deshalb die verlässliche Abschaltung. Nach Änderungen an Tempo oder Startlogik sollte der erste Bewegungsversuch ohne Person auf dem Band und mit griffbereitem Sicherheitsschlüssel erfolgen.

## Technische Grenzen

Der Sketch steuert nur FTMS (`0x1826`) und erwartet die Eigenschaften `0x2ACD` (Treadmill Data), `0x2ACC` (Features) und `0x2AD9` (Control Point). Start und Stopp folgen den standardisierten Opcodes `0x07` und `0x08,0x01`. Die grundsätzliche Programmsteuerung und die Rückmeldung von Tempo, Strecke und Trainingszeit wurden am Paragon X praktisch getestet. Die feinere Tempo-Rundung und das 100-m-Einlaufen müssen am Band noch überprüft werden.

Der Sketch belegt allein die BLE-Verbindung zum Band. Zwift kann in dieser ersten Fassung nicht gleichzeitig direkt mit dem Laufband verbunden sein. Apple Watch und HealthKit sind nicht Teil dieser Fassung.
