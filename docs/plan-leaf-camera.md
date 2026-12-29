# Plan: Blattkamera (zweiter ESP32-S3-CAM)

Stand: 2026-12-29. **Stufe 1: Code fertig, Blattkamera geflasht und am Schreibtisch getestet, noch nicht montiert.** Hardware: baugleich mit der Füllstandskamera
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
| Profile | `anzucht`, `mutter`, `haupt`, wie bei der Füllstandskamera. Genau eins ist aktiv; es wird **an der Kamera** gewechselt, wenn man sie umhängt, und übersteht einen Neustart. Der C6 schaltet sie nie um | Entscheidung 2026-12-29. In Stufe 1 ist das Profil nur die Angabe, welcher Bereich im Bild ist; Bildeinstellungen und Auswertung pro Profil kommen in Stufe 2 |
| Bedienung | ESPHome-Seite auf Port 80 (`web_server`, `local: true`) mit der Auswahl „Profile“ | Reicht für Stufe 1, keine eigene Seite nötig |
| Prüf-Komponente | `sensor_vision` kommt **nicht** auf die Blattkamera | Sie prüft Füllstandssensoren. Ein `/check` am falschen Gerät soll es nicht geben |
| Bild | Start mit 640×480 wie bisher, danach eine höhere Auflösung testen | Für Blattdetails hilft mehr Auflösung, sie kostet aber Bildrate und WLAN |

## Stufe 1: Livebild

**A. Code** (geht ohne das Board)
- [x] `camera_node/common.yaml` aus `camera.yaml` herausziehen: `esp32`, `psram`, `logger`, `wifi`, `ota`, `api`, `time`,
      beide `on_boot`-Schritte, `esp32_camera` mit Pinbelegung, Stream und Snapshot
- [x] `camera.yaml` behält Name, `external_components` und `sensor_vision`. Mit `esphome config` vor und nach dem Umbau
      vergleichen: Die aufgelöste Konfiguration muss inhaltlich gleich sein (ist sie; auch der erzeugte Code ist gleich)
- [x] `leafcam.yaml`: Name, Package, sonst nur Abweichungen (Auflösung, Spiegelung), dazu `web_server` und die Auswahl
      „Profile“ (Template-Select mit `restore_value`, Start: Haupt)
- [x] Tasks `leafcam:build | flash | run | snoop | config_validate`, gleich aufgebaut wie `cam:*`
- [x] Beide Firmwares bauen

**B. Erstes Flashen** (per USB, danach geht es per WLAN)
- [x] **Nur die Blattkamera anstecken.** Beide Kameras haben denselben USB-Chip und sind am Port nicht zu unterscheiden.
      Port mit `ls /dev/ttyUSB*` prüfen, dann `task leafcam:run CAM_DEVICE=/dev/ttyUSBx`
- [x] Boot-Log: OV5640 erkannt, 8 MB PSRAM, WLAN verbunden, keine Reboot-Schleife
- [x] MAC-Adresse aus dem Log nehmen, IP im Router reservieren, neu starten, Adresse hier und in `leafcam.yaml` eintragen.
      MAC `1C:29:04:31:1D:00`, reserviert: **`192.168.0.109`**

**C. Test**
- [x] Livebild und Einzelbild sauber, Bildrate und Ping messen (Vergleich erste Kamera: ~11 Bilder/s, Ping ~6 ms).
      Am Schreibtisch, sehr gutes WLAN (-14 dB), keine defekten Bilder:

      | Auflösung | Bilder/s | kB pro Bild | Ping im Mittel |
      |---|---|---|---|
      | 640×480 | 10,8 | 14 | 12 ms |
      | 800×600 | 10,8 | 19 | 6 ms |
      | **1024×768** | 9,3 | 29 | 7 ms |

- [x] Beide Kameras gleichzeitig streamen: Bleiben Bildrate, `/check` der Füllstandskamera (~0,5 s) und die Web-UI
      des C6 brauchbar? Ja (2026-12-29): Füllstandskamera 11–16 Bilder/s (allein 11–12), Blattkamera 9,5,
      Ping je ~6 ms, `/check` 0,5–0,9 s (allein ~0,55 s), Seite `/app` des C6 ~0,05 s wie ohne Streams.
      Direkt nach dem Einschalten war die Füllstandskamera kurz langsamer (6,8 Bilder/s, Lücken bis 1,5 s)
- [x] Profil umstellen, neu starten: Auswahl ist noch da. Gespeichert wird nur einmal pro Minute, also nach dem
      Umstellen nicht sofort den Strom trennen
- [x] Höhere Auflösung probieren (800×600, 1024×768) und die beste brauchbare behalten: 1024×768. Am Montageort
      nachmessen, ein Bild voller Blätter ist größer als das vom Schreibtisch
- [ ] Nach einem Tag: Läuft sie noch ohne Neustart? Wird das Board im Zelt zu warm?

**D. Montage** (Eigentümer)
- [ ] Nach dem Aufhängen das passende Profil an der Kamera wählen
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

- **Alles pro Profil:** Bildeinstellungen, Referenzwerte, Alarmgrenzen und Verlauf. Nach einem Profilwechsel nie mit Werten
  des alten Profils vergleichen. Zu klären: Soll es wie bei `/check` eine Meldung geben, wenn das Profil der Kamera und das
  Preset des C6 nicht zusammenpassen?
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

## Fragen

1. ~~Ist das zweite Board da?~~ Ja (2026-12-29).
2. ~~Welchen Bereich beobachtet es?~~ Umschaltbar über Profile, siehe „Entscheidungen“.
3. ~~Reicht ein Zuschauer gleichzeitig?~~ Ja.
4. Offen, erst für Stufe 2: Wo sollen die Bilder liegen (kelso, Nextcloud), und wie lange?
