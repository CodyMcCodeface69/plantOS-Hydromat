# Plan: Blattkamera (zweiter ESP32-S3-CAM)

Stand: 2026-12-29. **Nur Plan, noch nichts umgesetzt.** Hardware: baugleich mit der Füllstandskamera
(ESP32-S3-CAM N16R8, OV5640, CH340-USB), siehe „Board und Bring-up“ in `plan-water-level-plausibility.md`, Phase 4.

## Ziel

- **Stufe 1 (jetzt):** Livebild und Einzelbild vom Blattwerk im Browser. Keine Auswertung, keine Alarme.
- **Stufe 2 (später):** Blattfarbe auswerten und bei Veränderung melden (gelb, braun, blass, hängend).

Die Blattkamera steuert nichts. Der C6 muss für Stufe 1 weder geändert noch geflasht werden.

## Entscheidungen (Vorschlag)

| Punkt | Vorschlag | Grund |
|---|---|---|
| Name | `plantos-leafcam` („PlantOS Leaf Camera“) | Eigener Name ist Pflicht: Mit dem Namen `plantos-cam` hätten beide Boards dieselbe mDNS-Adresse |
| IP | eigene DHCP-Reservierung im Router, wie bei der `.133` | feste Adresse für Lesezeichen und später die Auswertung |
| Ports | gleich wie bei der ersten: `:8080` Stream (ein Zuschauer), `:8081` Einzelbild | nichts Neues zu merken |
| Dateien | `camera_node/common.yaml` (gemeinsame Hardware), `camera.yaml` und neu `leafcam.yaml` binden sie als Package ein | Die Korrekturen vom Bring-up (Kameratakt/WLAN, Stack, Log) stehen dann nur einmal da |
| Prüf-Komponente | `sensor_vision` kommt **nicht** auf die Blattkamera | Sie prüft Füllstandssensoren. Ein `/check` am falschen Gerät soll es nicht geben |
| Bild | Start mit 640×480 wie bisher, danach eine höhere Auflösung testen | Für Blattdetails hilft mehr Auflösung, sie kostet aber Bildrate und WLAN |

## Stufe 1: Livebild

**A. Code** (geht ohne das Board)
- [ ] `camera_node/common.yaml` aus `camera.yaml` herausziehen: `esp32`, `psram`, `logger`, `wifi`, `ota`, `api`, `time`,
      beide `on_boot`-Schritte, `esp32_camera` mit Pinbelegung, Stream und Snapshot
- [ ] `camera.yaml` behält Name, `external_components` und `sensor_vision`. Mit `esphome config` vor und nach dem Umbau
      vergleichen: Die aufgelöste Konfiguration muss inhaltlich gleich sein
- [ ] `leafcam.yaml`: Name, Package, sonst nur Abweichungen (Auflösung, Spiegelung)
- [ ] Tasks `leafcam:build | flash | run | snoop | config_validate`, gleich aufgebaut wie `cam:*`
- [ ] Beide Firmwares bauen

**B. Erstes Flashen** (per USB, danach geht es per WLAN)
- [ ] **Nur die Blattkamera anstecken.** Beide Kameras haben denselben USB-Chip und sind am Port nicht zu unterscheiden.
      Port mit `ls /dev/ttyUSB*` prüfen, dann `task leafcam:run CAM_DEVICE=/dev/ttyUSBx`
- [ ] Boot-Log: OV5640 erkannt, 8 MB PSRAM, WLAN verbunden, keine Reboot-Schleife
- [ ] MAC-Adresse aus dem Log nehmen, IP im Router reservieren, neu starten, Adresse hier und in `leafcam.yaml` eintragen

**C. Test**
- [ ] Livebild und Einzelbild sauber, Bildrate und Ping messen (Vergleich erste Kamera: ~11 Bilder/s, Ping ~6 ms)
- [ ] Beide Kameras gleichzeitig streamen: Bleiben Bildrate, `/check` der Füllstandskamera (~0,5 s) und die Web-UI
      des C6 brauchbar?
- [ ] Höhere Auflösung probieren (800×600, 1024×768) und die beste brauchbare behalten
- [ ] Nach einem Tag: Läuft sie noch ohne Neustart? Wird das Board im Zelt zu warm?

**D. Montage** (Eigentümer)
- [ ] Blick von schräg oben auf das Blattdach, mit Platz nach oben, weil die Pflanzen wachsen
- [ ] Nicht direkt in die Lampe schauen. Abstand zu Lampe, Sprühnebel und tropfendem Wasser; Netzteil mit eigener Leitung
- [ ] LEDs auf dem Board abdecken (Dunkelphase), gleich wie bei der Füllstandskamera
- [ ] Schärfe am echten Abstand prüfen, sonst Linse nachstellen (falls das Objektiv das zulässt)
- [ ] Für Stufe 2 mitdenken: feste Halterung, und eine kleine graue oder weiße Karte im Bild als Farbreferenz

**E. Abschluss**
- [ ] `AGENTS.md` (Abschnitt „Camera node“), `docs/README.md` und dieser Plan auf den neuen Stand, commit und push
- [ ] Optional: Link auf das Livebild in der Seite `/app` des C6 (`ui/app.html`). Kommt erst mit dem nächsten C6-Flash an

**Fertig, wenn** das Livebild am Montageort einen Tag ohne Neustart läuft und die Füllstandskamera unverändert arbeitet.

## Stufe 2: Auswertung (später, nur Ideen)

- **Farbe braucht feste Bedingungen:** Belichtung, Gain und Weißabgleich fest einstellen und nur bei stabilem Growlight
  messen. Sonst misst man die Automatik der Kamera statt der Blätter. Die Einstellungen der Kalibrier-Seite lassen sich dafür
  vermutlich wiederverwenden.
- **Trend statt Einzelwert:** jeden Tag zur gleichen Lichtzeit messen und mit den Vortagen vergleichen. Mögliche Werte:
  Anteil Grün / Gelb / Braun, mittlerer Farbton, bedeckte Fläche (Wachstum).
- **Zuerst Bilder sammeln:** Vor jeder Alarmgrenze ein paar Wochen Einzelbilder speichern (ein Bild alle 1–2 h bei Licht), am besten
  auf dem Server statt auf dem Board. Ohne echte Beispiele wären die Grenzen geraten.
- **Alarme:** Vorschlag: am C6 vorbei, über ein eigenes MQTT-Topic an kelso und Telegram. Die Blattfarbe steuert keine
  Pumpe, also soll sie auch den Produktiv-Controller nicht belasten. `plantos/alerts` bleibt dem C6 vorbehalten.
- **Kein automatisches Nachdüngen** aus dem Bild: Gelbe Blätter haben viele Ursachen (pH, Licht, Alter, Wasser).

## Offene Fragen

1. Ist das zweite Board schon da?
2. Welches Zelt oder Preset soll es beobachten (Anzucht, Mutter, Haupt)?
3. Reicht ein Zuschauer gleichzeitig beim Livebild?
4. Stufe 2: Wo sollen die Bilder liegen (kelso, Nextcloud), und wie lange?
