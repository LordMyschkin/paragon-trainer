# Paragon Trainer Web-App

Öffnen: https://lordmyschkin.github.io/paragon-trainer/

Safari auf dem iPad bietet kein Web Bluetooth. Auf iPadOS 16 die HTTPS-Seite direkt in Bluefy öffnen. Die Web-App nutzt FTMS für Messwerte und Steuerung. Programme werden nur im lokalen Browser-Speicher abgelegt.

## Build

`npm install` und `npm run build` erzeugen `index.html` aus `index.template.html` und `app.js`. Babel übersetzt die Syntax für ältere Browser; der Code wird direkt in die HTML-Datei eingebettet. Nach Änderungen muss die erzeugte `index.html` mit veröffentlicht werden.

## Stand

Am Mac wurde `JFTMParagon X` verbunden. FTMS meldete Tempo- und Steigungssteuerung sowie erfolgreiche Übernahme der Steuerung. Der Browser-Test am iPad und das tatsächliche Starten und Stoppen des Laufbands sind noch offen. Das Programm startet nach einem Countdown über FTMS und erhöht das Tempo in Schritten von höchstens 1 km/h. Vor einem Lauf den Sicherheitsschlüssel befestigen, auf den seitlichen Trittflächen stehen und die physische Stopptaste griffbereit halten. Ein Stoppbefehl über Bluetooth kann bei Verbindungsverlust nicht garantiert werden.
