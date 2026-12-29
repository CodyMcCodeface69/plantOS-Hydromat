# Plan: Plausibilitätsprüfung Wasserstandssensoren + pH+ über Zulauf

Stand: 2026-12-29. Geschrieben gegen `99a181e`, Phase 1 umgesetzt auf dem Overhaul-Stand (`d4d0358`+).
Die Abschnitte „Ist-Zustand“ und „Lücken“ beschreiben den Code **vor** Phase 1. Der
ESP32-S3-CAM ist seit 2026-12-29 da. Kamera-Firmware (4a) läuft auf dem Board, die C6-Seite (4b, Teil) ist im
Code, aber nicht geflasht. Phase 0–3 hängen nicht davon ab.

## Nächste Schritte (hier weitermachen)

Reihenfolge einhalten: „Camera Check“ erst einschalten, wenn die Kamera kalibriert ist.

**A. Kamera am Tank**
- [ ] Montieren, alle 3 Sensoren und möglichst eine Fläche für die Licht-Box im Bild. Livebild: `http://192.168.0.133:8080`.
      Schärfe und Bildwinkel prüfen
- [ ] LEDs auf dem Board abdecken oder abschalten (Dunkelphase)
- [ ] Growlight an, mindestens 5 min warten, dann auf `http://192.168.0.133/` das Profil des aktiven Presets kalibrieren:
      Belichtung, Gain und Weißabgleich fest einstellen, Sensoren suchen, Licht-Box mit Lampe **an** und **aus** messen,
      speichern, testen, aktivieren
- [ ] Probe: `http://192.168.0.133/check?expect=haupt` liefert `error:null` und dreimal `true`
- [ ] Je einen Sensor abnehmen und verschieben: `false`? Kamera leicht drehen: `scene_mismatch`? Wenn nicht, die
      Grenzwerte in `camera_node/components/sensor_vision/check_logic.h` anpassen (bisher Schätzwerte)

**B. C6 flashen** (geht auch vor A, der Schalter ist ab Werk aus)
- [ ] Flash freigeben. Ruhiger Moment: IDLE, keine Füllung oder pH-Korrektur. Vorher Git-Stand der laufenden Firmware
      notieren, das ist das Rollback-Ziel. Er steht in `elf-archive/INDEX.txt` auf dem Rechner, der zuletzt geflasht hat
      (auf dem Ubuntu-Laptop gibt es die Datei nicht). Sind seitdem mehr Änderungen dazugekommen, auch deren Zeilen in
      `plan/TEST_ON_DEVICE.md` prüfen. Dann `task run OTA=true`
- [ ] Prüfen nach `plan/TEST_ON_DEVICE.md`, Abschnitt „Camera check“. Mit Schalter aus zeigt „Camera“ `Off`

**C. Einschalten** (braucht A und B)
- [ ] „Camera Check“ an. „Camera“ zeigt `haupt: ok, …`
- [ ] Abfalltest: HIGH abnehmen, „Camera Check Now“. Nach etwa 1 min kommen Alarm und Füllsperre. Sensor zurück,
      „Water Level Fault Reset“
- [ ] Einige Tage laufen lassen, dann Fehlalarme und Neustarts beider Geräte ansehen (`tools/plantos-logs.py -s 3d -t alert`)

**D. Messen und entscheiden** (Eigentümer, unabhängig von A–C)
- [ ] Freibord über HIGH, Nachtverbrauch, 2–3 geloggte Fills, pH-Wirkung von Leitungswasser (Details: Phase 0)
- [ ] Hat Anzucht Wasserstandssensoren? (Offene Frage 7)

**E. Danach im Code**
- [ ] Licht-an-Fenster für automatische Fills (`isLightOn()`): braucht C (kalibriertes `light_on`) und den Nachtverbrauch aus D.
      Dabei klären: Der Check läuft alle 30 min, der Plan verlangt ein Ergebnis jünger als 10 min
- [ ] Rest von Phase 2 (Plausibilität über Reihenfolge und Zeit): braucht die geloggten Fills aus D
- [ ] Phase 3 (pH+ über Zulauf) mit Kamera-Freigabe pro Portion: braucht C, Freibord und pH-Wirkung aus D
- [ ] Phase 5 (Overflow-Sensor): braucht einen freien GPIO (Offene Frage 5)

## Ziel

1. Ein abgefallener oder defekter Wasserstandssensor (XKC-Y23-V) darf **nie zum Überlauf** führen.
2. **pH zu niedrig** soll künftig durch Frischwasser-Zulauf korrigiert werden (statt nur `PH_TOO_LOW`-Alarm).
   Das ist der kritische Fall: Der Tank ist dabei meist schon im Band NORMAL (zwischen LOW und HIGH),
   d. h. der einzige Sensor, der den Zulauf stoppt, ist **HIGH**. Fällt genau HIGH ab, gibt es heute
   keine zweite Barriere.
3. Eine ESP32-S3-CAM (OV5640) prüft optisch, ob die Sensoren noch am Tank sitzen, und gibt den
   Zulauf frei.

## Eckdaten (aus `plantOS.yaml`)

| Größe | Wert |
|---|---|
| Ventil-Durchfluss | 100 mL/s (6 L/min) |
| Volumen LOW→HIGH (`tank_volume_delta_liters`) | 27,4 L → 274 s |
| Volumen EMPTY→HIGH (`total_tank_volume_liters`) | 47,5 L → 475 s |
| Grundfläche 57×37 cm | **1 cm Füllhöhe ≈ 2,1 L ≈ 21 s Ventil** |
| ASG-Backstop WaterValve | 600 s = 60 L |
| Freibord über HIGH bis Überlauf | **unbekannt, muss gemessen werden** (bestimmt alle Margen unten) |

Fehlerbild eines abgefallenen XKC-Y23-V: Er meldet dauerhaft „kein Wasser“ (OFF). Elektrisch ist das
nicht von „Wasser unter dem Sensor“ zu unterscheiden. Erkennbar ist es nur an **Reihenfolge und
Zeitverhalten** oder **optisch**.

## Ist-Zustand

### Schon vorhanden
- Kein Blind-Fill: `WATER_FILLING` und `FEED_FILLING` brechen ab, wenn `hasWaterLevelSensors()` false ist.
- `FEED_FILLING`: Vorab-Check „alle 3 Sensoren OFF“. Das Timeout wird aus Volumen und Durchfluss berechnet (×1,2).
- `WATER_FILLING`: Stoppt bei HIGH. Nach 10 min Timeout gibt es den Alarm `HARDWARE_WATER_SENSOR_HIGH`.
- `checkWaterLevelPlausibility()` (heute `health_checks.cpp`) prüft nur `HIGH=ON && EMPTY=OFF`. Es läuft nur
  periodisch in IDLE, nicht während Füllen oder Leeren.
- `ph_cycle_water_filled_`: Die K-Faktor-Lernlogik ignoriert Zyklen mit Wasserzugabe. Das passt schon
  zu pH+ über Zulauf.

### Lücken und Bugs (Überlaufrisiko schon heute)
1. **`WATER_FILLING` Timeout fix 600 s = 60 L**, mehr als das gesamte Tankvolumen (47,5 L). Fällt HIGH
   ab, läuft der Tank über. Das ist exakt das Szenario, das du für pH+ befürchtest, und es existiert
   bereits beim Auto-Fill.
2. **`FEED_FILLING` Erfolg verlangt `HIGH && LOW`.** Fällt LOW ab, wird HIGH erreicht, aber es wird
   weitergefüllt bis zum Timeout (Reservoirwechsel: 47,5 × 1,2 = 57 L, also ~9,5 L über HIGH).
3. **`FEED_FILLING` macht nach dem Timeout normal mit `FEEDING` weiter.** Es dosiert also Nährstoffe in
   ein unbekanntes Volumen, ohne Alarm-Kontext.
4. **`FEED_FILLING` hat keinen Mid-Fill-Abbruch**, wenn die Sensoren verschwinden (`WATER_FILLING` hat einen).
5. Der Zustand `HIGH=ON, LOW=OFF` (laut FSMINFO-Tabelle **ERROR**) wird nirgends geprüft.
6. Die Plausibilitätsprüfung läuft nicht während der Wasser-States.
7. ~~Kleinkram: `static`-Variablen in den Fill-Handlern~~ (im Overhaul schon behoben, `ee678f5`).
8. ~~**Auto-Feed bricht ab:**~~ Es startete bei H/L/E=001, `startFeed()` prüft nur HIGH/LOW, `FEED_FILLING`
   verlangte aber alle drei aus. Behoben am 2026-12-24 (Commit nach Phase 1): normaler Feed braucht
   HIGH und LOW aus, der Reservoirwechsel weiter alle drei.
9. ~~PSM-Eventnamen bei der Wiederherstellung~~ (im Overhaul schon behoben, `652266c`).

## Konzept: drei unabhängige Barrieren

```
Barriere 1  Firmware-Plausibilität   Reihenfolge + erwartete Zeit pro Sensor-Übergang      (Phase 1-2)
Barriere 2  Kamera-Freigabe          Sensoren optisch am Platz, frisch geprüft            (Phase 4)
Barriere 3  Mengenbegrenzung         pH+-Zulauf nur in kleinen Portionen + Tagesbudget    (Phase 3)
(Empfohlen) Hardware-Überlaufschutz  4. Sensor/Schwimmer über HIGH                         (Phase 5)
```

Die Kamera allein reicht als Sicherheitsbarriere nicht: Beschlagen, Licht, WLAN oder ein Absturz des
S3 führen zu „keine Aussage“. Deshalb ist sie **Freigabe-Bedingung (fail-safe)**: kein frisches
Kamera-OK bedeutet kein pH+-Zulauf. Die Mengenbegrenzung begrenzt den Schaden, falls Kamera und HIGH
gleichzeitig falsch liegen.

---

## Phase 1: Bestehende Überlauf-Lücken schließen (ohne neue Hardware)

> **Umgesetzt 2026-12-24 (noch nicht auf dem Gerät getestet).** Code: `beginGuardedFill()` /
> `updateGuardedFill()` in `water_ops.cpp`, Host-Tests in `tests/test_water_ops.cpp`, Doku in
> `FSMINFO.md` Abschnitt 3 „Guarded Fill“, Gerätetest in `plan/TEST_ON_DEVICE.md`.
> Abweichungen vom Entwurf unten:
> - Segmente statt Startband: BELOW_EMPTY (20 % von `total`, Platzhalter in `plan/TO_MEASURE.md`),
>   EMPTY_TO_LOW (`total − delta`), LOW_TO_HIGH (`delta`), jeweils +10 %. Die Volumen kommen aus dem
>   aktiven Preset. Wird **innerhalb** des Bands NORMAL gestartet (LOW schon ON, nur manuell möglich),
>   ist der Pegel unbekannt. Dann gilt ein **Top-up-Deckel von 15 % von `delta` ohne Fehler** (Haupt
>   4,1 L, Mutter 0,8 L) statt `delta` als Worst Case, denn mit `delta` könnten bis zu 27 L überlaufen.
> - Marge fest 10 % (`FILL_TIMEOUT_MARGIN`), noch keine UI-Number. Nach dem Messen des Freibords anpassen.
> - Globale ASG-Grenze **bleibt 600 s**. Der Worst-Case-Pfad aus leerem Tank liegt bei ~632 s. Ein
>   Absenken auf 525 s würde legitime Fills abschneiden. Die ASG bleibt reiner Backstop. Das Kommando
>   bekommt die Pfadsumme, gedeckelt auf 600 s.
> - Alarmnamen: bestehende `HARDWARE_WATER_SENSOR_HIGH/_EMPTY` weiterverwendet, neu `_LOW`,
>   `WATER_LEVEL_IMPLAUSIBLE`, `WATER_LEVEL_FAULT_LATCHED` („Fills Blocked“).
> - Der Latch sperrt auch manuelle Fills, nicht nur automatische. UI: Button „Water Level Fault
>   Reset“, Text-Sensor „Water Level Fault“.
> - `isLightOn()` ist noch nicht dabei (kommt mit Phase 2 oder 4).

**Gemeinsame Fill-Logik.** Eine Hilfsfunktion für `WATER_FILLING`, `FEED_FILLING` und später `PH_WATER_DOSING`:

- **Start-Band bestimmen** aus den Sensoren beim Eintritt: EMPTY-Band, LOW-Band oder NORMAL-Band.
- **Maximal erlaubtes Volumen bis HIGH** aus dem Band:
  - Band LOW (EMPTY=ON, LOW=OFF): `total - delta`. Das Volumen EMPTY→LOW ist aus `total - delta`
    ableitbar (= 20,1 L).
  - Band NORMAL (LOW=ON): `delta`, Worst Case.
  - Leer (alles OFF, Reservoirwechsel): `total`.
- **Deadline neu setzen bei jedem Übergang.** Schaltet LOW während des Füllens OFF→ON, ist der Pegel
  exakt bekannt. Ab dann gilt `delta × (1 + Marge)`. Gleiches gilt für EMPTY.
- **Marge** konfigurierbar (`fill_timeout_margin`, Default 10 %), aber **gedeckelt durch das Freibord**:
  `Marge_L ≤ Freibord_L / 2`.
- **Erfolg = HIGH=ON**, unabhängig von LOW (behebt Bug 2). Ist dabei LOW=OFF, kommt der Alarm
  `WATER_LEVEL_LOW_SENSOR_SUSPECT`.
- **Timeout ist ein Fehler, kein Erfolg:** Ventil zu, Alarm `WATER_LEVEL_HIGH_SENSOR_SUSPECT`, das
  Flag `water_level_fault_latched_` (NVS) setzen und nach IDLE gehen. Kein `FEEDING`, keine
  EC/pH-Folge (behebt Bug 1 und 3).
- **Mid-Fill-Abbruch** bei Sensorverlust auch in `FEED_FILLING` (Bug 4).
- ASG-Kommando pro Fill mit der **berechneten** Dauer (+5 s), nicht 600 s. Den globalen
  `setMaxDuration("WaterValve", …)` auf `total × 1,1 / flow` ≈ 525 s senken.

**Latch.** Solange `water_level_fault_latched_` gesetzt ist, werden alle automatischen Fills
(Auto-Fill, Auto-Feed, Reservoirwechsel, pH+-Zulauf) abgelehnt. Zurückgesetzt wird es per Button
„Water Level Fault Reset“ (`sg_controller_actions`), nach Sichtprüfung.

## Phase 2: Plausibilität über Reihenfolge und Zeit

`checkWaterLevelPlausibility()` wird erweitert und läuft **jede Sekunde in allen States** (billig, nur
GPIO-Cache lesen). Der heutige 60-s-Takt in IDLE entfällt.

| Prüfung | Bedingung | Reaktion |
|---|---|---|
| Statisch unmöglich | `HIGH && !LOW`, `HIGH && !EMPTY`, `LOW && !EMPTY` | Alarm + Latch, laufenden Fill sofort stoppen |
| Reihenfolge beim Füllen | Übergänge müssen EMPTY→LOW→HIGH sein; ein „Sprung“ ist unmöglich | Alarm + Latch |
| Reihenfolge beim Leeren | HIGH→LOW→EMPTY OFF | Alarm |
| Zeitfenster beim Füllen | Nach dem LOW-Übergang muss HIGH in `delta/flow × (1 ± Toleranz)` kommen. **Zu früh** heißt ebenfalls Sensor verrutscht | Stop + Alarm + Latch |
| Rückfall ohne Abfluss | Sensor fällt ON→OFF, obwohl Pumpe und Ventil aus sind und seit <X h keine Leerung lief, und dabei schneller als realistisch verdunstet wird (z. B. HIGH fällt <10 min nach Fill-Ende) | Warnung `WATER_LEVEL_SENSOR_DROP`. Kandidat für „abgefallen“ |
| Prellen | >N Flanken pro Minute an einem Sensor | Warnung (lose Montage, Wellen durch Luftpumpe?) |

Die Toleranzen werden aus den Logs der echten Füllvorgänge bestimmt (Phase 0 unten).

Neue Werte für `CentralStatusLogger`: letzter Übergang pro Sensor (Zeit, Richtung),
`water_level_fault_latched_`, Startband und Restvolumen des aktuellen Fills.

## Phase 3: pH+ über Zulauf (neuer State)

Der neue State `PH_WATER_DOSING` ersetzt den heutigen `PH_TOO_LOW`-Alarmpfad in `PH_CALCULATING`, wenn
`auto_ph_up_water_enabled_` gesetzt ist (Switch, `sg_controller_settings`).

**Eintrittsbedingungen (alle):**
- Sensoren verfügbar, kein Latch, kein Night/Pause/Shutdown, **`isLightOn()`** (Phase 4, Licht-an-Fenster).
- Zustand plausibel, und `HIGH=OFF` (es gibt Freibord unter HIGH).
- **Kamera-OK frisch** (`camera_check_age < 10 min`, alle 3 Sensoren erkannt). Siehe Phase 4.
- Tagesbudget nicht erschöpft.

**Ablauf:**
1. Portion berechnen: `V = min(V_portion_max, Rest-Tagesbudget, V_bis_HIGH_worst_case)`.
   `V_portion_max` ist konfigurierbar, Default **2 L = 20 s ≈ 1 cm**. Damit ist der Schaden bei
   gleichzeitigem Versagen von HIGH und Kamera auf eine Portion begrenzt.
2. Ventil auf für `V/flow`. Stopp bei HIGH=ON (wie jeder Fill). ASG-Dauer = Portionsdauer + 2 s.
3. `ph_cycle_water_filled_ = true`, Stabilisierung (z. B. 5 min, Luftpumpe mischt).
4. Messen (`PH_MEASURING`):
   - pH im Ziel: fertig.
   - Weiter zu niedrig und Budget übrig: nächste Portion. **Vorher Kamera-Check erneut anfordern.**
   - HIGH erreicht oder Budget leer, pH trotzdem zu niedrig: Alarm `PH_TOO_LOW` mit Hinweis
     „Zulauf ausgeschöpft“, eventuell Teilwechsel vorschlagen (Option, siehe offene Fragen).
5. EC sinkt durch die Verdünnung. Danach `auto_ec_check_pending_` setzen, damit nachgedüngt wird.

**Ist der Tank voll (HIGH=ON)?** Dann ist pH+ über Zulauf unmöglich. Option „Teilwechsel“: X L über
die WastewaterPump ablassen und X L nachfüllen. Die Abpumprate ist aber nicht kalibriert, das
braucht eine Kalibrierung. Gehört in eine spätere Phase.

**Tagesbudget:** z. B. `≤ 10 L/Tag` pH+-Zulauf, Zähler in NVS mit Datum (Muster wie `AUTOFEED_`).

## Phase 4: Kamera-Knoten (ESP32-S3-CAM, OV5640)

**Board und Bring-up (Stand 2026-12-29)**

| Punkt | Ergebnis |
|---|---|
| Chip | ESP32-S3 (QFN56) rev v0.2, mit `esptool.py flash_id` ausgelesen |
| Flash / PSRAM | 16 MB (quad, 3,3 V) / 8 MB eingebettet (N16R8 bestätigt) |
| USB | CH340 (`1a86:7523`), am Laptop `/dev/ttyUSB0`, Konsole auf UART0 |
| Werksfirmware | nur eine LED-/USB-Demo von Espressif (`led_strip`), kein Kameratest |
| Kamerasensor | OV5640 erkannt (PID 0x5640, SCCB 0x3c) |
| Pinbelegung | übliche S3-CAM-Belegung (wie ESP32-S3-EYE), am Board bestätigt, siehe `camera_node/camera.yaml` |
| Bild | 640×480 JPEG sauber, Stream ~11 Bilder/s, Snapshot < 0,1 s; IP `192.168.0.133` (im Router reserviert), mDNS `plantos-cam.local` |

- [x] Bring-up-Firmware `camera_node/camera.yaml` (nur Livebild :8080 und Snapshot :8081) und Tasks `cam:*`
- [x] Geflasht 2026-12-29: Sensor, PSRAM, WLAN, Stream und Snapshot laufen
- [x] WLAN-Störung durch den 20-MHz-Kameratakt behoben (Ping-Median 58 → 7 ms): Treiberstärke am XCLK-Pin auf
      Minimum. Außerdem Reboot-Schleife behoben: `cam_hal`-Warnungen ließen den Stack von `cam_task` überlaufen
      (Log aus, Stack 4096). Gehört auch in die spätere Prüf-Firmware
- [ ] Schärfe und Bildwinkel am Montageort prüfen (alle 3 Sensoren im Bild?)
- [ ] LEDs auf dem Board finden (Power, Status, RGB) und dunkel bekommen
- [x] Entscheidung 2026-12-29: **Option A (ESPHome + eigene Komponente)**. Die Kamera bleibt auf JPEG, der S3 dekodiert
      es für die Auswertung in halber Größe (320×240 Graustufen). Damit entfällt der Formatwechsel
- [x] Protokoll `docs/camera-protocol.md`, Rechenlogik mit Host-Tests, Komponente `sensor_vision` mit `/check`,
      `/status`, `/measure` und drei Profilen im NVS. Am Board getestet: ~0,5 s pro Check, auch neben dem Stream
- [x] Kalibrier-Seite `http://192.168.0.133/` (Boxen, automatische Suche, Belichtung/Gain/Weißabgleich pro Profil, Licht,
      Live-Test, Aktivieren mit 5 Bildern in Folge; ein Profilwechsel läuft über dieselbe Prüfung). Am Board getestet,
      aber noch ohne echte Sensoren. Bis zur Kalibrierung antwortet `/check` mit `not_confirmed`
- [x] C6-Seite im Code (2026-12-29, **noch nicht geflasht**): Abfrage, Alarme, Latch bei fehlendem Sensor, Switch
      „Camera Check“ (Standard **aus**), Text-Sensor „Camera“. Verhalten: FSMINFO „Camera Check“. Abweichungen: eigener
      HAL-Task statt Shelly-Worker (eine hängende Kamera darf „Ablaufpumpe AUS“ nicht 10 s aufhalten); Latch und
      `CAMERA_MOVED` erst nach zwei gleichen Ergebnissen; zusätzlich `CAMERA_OFFLINE` und `CAMERA_PROTOCOL`
- [ ] Bewusst offen: Licht-an-Fenster für automatische Fills (`isLightOn()`). Ohne kalibriertes `light_on` würde es
      alle automatischen Fills sperren, und der Nachtverbrauch (Phase 0) ist noch nicht gemessen
- [ ] Bewusst offen: Kamera-Freigabe für den pH+-Zulauf, gehört zu Phase 3 (State existiert noch nicht)
- [ ] Test ohne Marker am Tank; dabei die Grenzwerte in `check_logic.h` prüfen (bisher Schätzwerte)

**Hardware und Montage**
- Fester Halter, Blick auf alle 3 Sensoren (Weitwinkel-Linse prüfen). Linse gegen Beschlagen
  schützen: Abstand zum Wasser, eventuell Abdeckung oder kleines Lüftungsloch.
- **Erst ohne Marker testen.** Die Sensoren sind weiß, der Tank ist schwarz. Das ergibt starken
  Kontrast, der in Graustufen reicht, sodass Farben und Growlight-Spektrum keine Rolle spielen.
  Erkennung pro Sensor über eine enge ROI (fest im Referenzbild eingemessen):
  - **Anteil heller Pixel** in der ROI über einer Schwelle. Fällt er stark ab, ist an der Stelle nur
    noch schwarzer Tank zu sehen, der Sensor ist also abgefallen.
  - **Schwerpunkt der hellen Fläche** gegenüber der Referenz. Verschiebt er sich nach unten, ist der
    Sensor verrutscht, aber noch in der ROI. Das ist kritisch, weil sich damit der Schaltpunkt
    verschiebt.
  - Risiken: Glanzlichter des Growlights auf dem Tank (helle Flecken) und weiße Kabel im Bild. Dagegen
    helfen Mindestfläche und Form (Rechteck des Sensors) sowie ROI-Lage abseits der Kabelführung.
- **Marker nur als Rückfallebene**, falls der Test ohne Marker unzuverlässig ist: ein
  Schwarz/Weiß-Aufkleber (z. B. ArUco) direkt auf dem Sensor, nicht auf dem Tank.
- **Kein eigenes Licht.** In der Blüte braucht es nachts absolute Dunkelheit. Der Check läuft nur
  unter Growlight (siehe „Licht-an-Fenster“ unten). Deshalb Graustufen-Auswertung, Weißabgleich und
  Belichtung fest einstellen, nicht automatisch (sonst wandern Helligkeitsschwellen).
- **Alle LEDs auf dem S3-Board aus:** Power-LED abkleben oder auslöten, Status-LED und eventuelle
  Blitz-LED per Firmware dauerhaft aus. Sonst leckt das Board selbst Licht in die Dunkelphase.
- Optional später: Schauglas oder Schwimmer-Fahne im Bild. Dann kann die Kamera den **Pegel selbst
  ablesen**, eine echte zweite Pegelmessung.

**Firmware-Optionen auf dem S3**

| Option | Pro | Contra |
|---|---|---|
| A: ESPHome + eigene Komponente, die im Frame (RGB565/Graustufe, 320×240) Sensor-ROIs vergleicht | gleiche Toolchain, Web-UI, OTA | Formatwechsel JPEG/RGB zur Laufzeit in `esp32_camera` hakelig; Custom-Code nötig |
| B: ESP-IDF + esp32-camera + kleiner HTTP-Server (`/check` → JSON, `/snapshot.jpg`) | volle Kontrolle, Erkennung frei wählbar | zweite Toolchain neben ESPHome |
| C: S3 liefert nur Snapshots, Auswertung auf Hetzner (OpenCV), Ergebnis per MQTT zurück | einfachste CV | **Safety hängt am Internet**, nicht als Freigabe geeignet, nur für Zeitraffer und Fernsicht |

Vorschlag: **A oder B für den Check, C zusätzlich für Pflanzen-Zeitraffer.** Entscheidung nach einem
Prototyp ohne Marker. Wichtig ist das feste Bild, dann reicht ROI-Vergleich gegen ein Referenzbild
(heller Flächenanteil und Schwerpunkt pro Sensor-ROI).

Die Kalibrier-App (unten) braucht ein Kamerabild mit Overlay und verschiebbaren Boxen. Das kann die
generische ESPHome-Web-UI nicht, sie zeigt keine Kamerabilder. In beiden Fällen braucht es also eine
**eigene kleine Seite auf dem S3**. Bei A hängt man sie als eigenen Handler an `web_server_base`.
OTA, WLAN, Logger und die Entities (Profil-Select, Buttons, Status) kommen dann weiter von ESPHome.
Das spricht eher für **A mit eigener Seite**. Für den S3 kommt in jedem Fall die Xtensa-Toolchain
dazu (Plattenplatz prüfen).

**Entscheidung Repo-Struktur (2026-12-24): kein zweites Repo, Unterordner im PlantOS-Repo.**

```
plantOS-testlab/
├── plantOS.yaml              # C6
├── components/               # C6-Komponenten (unverändert)
├── camera_node/
│   ├── camera.yaml           # S3: ESPHome 2025.4.2, esp32-s3, OV5640, N16R8 (PSRAM)
│   └── components/           # S3-Komponenten, z. B. sensor_vision (ROI-Check, Profile, Kalibrier-Seite)
└── docs/camera-protocol.md   # Vertrag C6 ↔ S3: /check, expect/profile, Fehlercodes, Versionsfeld
```

- **Warum ein Repo:** Die Schnittstelle ist sicherheitsrelevant. Änderungen an Fehlercodes oder an der
  Bedeutung von Feldern betreffen C6-HAL und S3 zugleich und gehen in **einem** Commit. Gleiche
  ESPHome-Version aus dem Flake, Xtensa-Toolchain zusätzlich im projektlokalen `.platformio/`. Jede
  YAML hat ihr eigenes Build-Verzeichnis unter `.esphome/`. Passt zum Overhaul-Ziel „nur `main`,
  aufgeräumter Baum“.
- **Trennung:** S3-Komponenten liegen nur unter `camera_node/components/`, nie in `components/`.
  Jede YAML bindet nur ihren eigenen Komponenten-Ordner ein.
- **Taskfile:** eigene Tasks `cam:build`, `cam:flash`, `cam:run`, `cam:snoop`, `cam:log`,
  `cam:config_validate` (gleiche Muster wie die C6-Tasks, nur andere YAML).
- **Protokoll-Version:** Die `/check`-Antwort trägt ein Feld `proto` (Ganzzahl). Der C6 akzeptiert nur
  die Version, die er kennt. Bei einer anderen Version gilt `error: proto_mismatch`, also keine
  Freigabe und ein Alarm. Das schützt, falls nur eines der Geräte neu geflasht wurde.
- **AGENTS.md** bekommt einen kurzen Abschnitt `camera_node/`: schaltet keine Aktoren, liefert nur
  Bilder und `/check`, die HAL-Regel gilt für den C6. Dazu die Board-Daten (Pins der Kamera, PSRAM)
  nach Lieferung.
- **Wann man das überdenken sollte:** bei einem Wechsel auf reines ESP-IDF (Option B, anderes
  Build-System) oder wenn die Kamera unabhängig von PlantOS weiterverwendet werden soll.

**Schnittstelle zu PlantOS (3-Schichten-konform)**
- S3 bietet `GET /check?expect=<preset>` an und antwortet mit
  `{"ts":…, "profile":"haupt", "expect":"haupt", "error":null, "calib":"confirmed", "scene_match":0.91, "high":true, "low":true, "empty":true, "confidence":0.93, "img_ok":true, "light_on":true, "luma":142}`
  - `img_ok` = false bei Dunkelheit, Unschärfe oder Beschlag.
  - `light_on` = mittlere Helligkeit der Licht-ROI des Profils über dessen Schwelle, mit Hysterese.
  - `calib` = `none` / `calibrated` / `confirmed` (siehe Kalibrier-App).
  - `scene_match` = Ähnlichkeit des aktuellen Bilds zum Referenzbild des Profils.
  - **Zwei Profile, Agreement Pflicht.** Der S3 hat ein **eigenes aktives Profil**. Es wird nur
    lokal in der Kalibrier-App gewechselt, also beim Umhängen. Der C6 schickt sein aktives Preset nur
    als Erwartung (`expect`) mit, er **schaltet den S3 nie um**. Wechselt nur eine Seite, liefert
    sonst derselbe Bildausschnitt Ergebnisse für ein falsches Profil.
  - `error` (alle Sensor- und Lichtfelder sind dann `null`, der C6 wertet es als „keine Aussage“):

    | `error` | Bedingung | Reaktion C6 |
    |---|---|---|
    | `profile_mismatch` | `profile ≠ expect` | **Alarm `CAMERA_PROFILE_MISMATCH`**, keine Freigabe. Löst sich selbst, sobald beide gleich sind |
    | `profile_switching` | Profilwechsel am S3 läuft noch (Verifikation, siehe unten) | keine Freigabe, kein Alarm |
    | `not_confirmed` | Profil ist `none` oder `calibrated` | keine Freigabe, Text-Sensor „nicht bestätigt“ |
    | `scene_mismatch` | `scene_match` unter der Schwelle | **Alarm `CAMERA_MOVED`**, keine Freigabe. **Kein** Sensor-abgefallen-Alarm |
    | `img_bad` | `img_ok` false (dunkel, unscharf, beschlagen) | keine Freigabe; dunkel im Licht-aus-Fenster ist kein Fehler |
- **HAL:** neuer Request-Typ im Shelly-Worker-Task (gleiche Queue-Mechanik, eigener Host,
  `CONF_CAMERA_HOST`). Dazu `requestCameraCheck()`, `getCameraCheck()` mit Zeitstempel und ein
  Callback. Kein HTTP in `loop()`.
- Laufzeit-Switch „Camera Check“ (wie „Shelly Integration“). Aus bedeutet: pH+-Zulauf gesperrt,
  nicht „ohne Kamera erlaubt“.
- C6-Web-UI: Text-Sensor „Kamera“, z. B. `haupt · bestätigt 2026-12-24 · Szene 91 %`,
  `mutter · NICHT KALIBRIERT` oder `FEHLER: Kamera=mutter, C6=haupt`, dazu ein Link auf die
  Kalibrier-App des S3.
- **Controller:** fordert vor jeder pH+-Portion einen Check an und wartet maximal 15 s auf das
  Ergebnis. Fehlt es, hat es einen `error` oder ist es negativ, wird nicht gefüllt. Den Latch und den
  Alarm `WATER_LEVEL_SENSOR_MISSING_VISUAL` setzt nur ein Ergebnis **ohne** `error` (gleiches Profil,
  bestätigt, Szene passt), in dem ein Sensor fehlt. Nur dann ist „Sensor abgefallen“ die plausible
  Erklärung und nicht „Kamera umgehängt“ oder „falsches Profil“.
- Zusätzlich periodischer Check (z. B. alle 30 min, nur im Licht-an-Fenster) für frühen Alarm,
  unabhängig von pH.
- Optional, sobald die Kamera stabil läuft: Freigabe auch für Auto-Fill und Reservoirwechsel.

### Kamera-Profile und Kalibrier-App

Die Kamera wird zwischen den Systemen umgehängt. Jedes PlantOS-Preset (`anzucht` / `mutter` /
`haupt`, siehe FSMINFO „Presets“) hat
deshalb **ein eigenes Kamera-Profil**, und nach jedem Umhängen ist eine Neukalibrierung nötig.

**Inhalt eines Kamera-Profils** (auf dem S3, LittleFS oder NVS; 16 MB Flash reichen locker):

| Feld | Zweck |
|---|---|
| Sensor-ROIs HIGH / LOW / EMPTY | Lage und Größe, plus Referenzwerte (heller Flächenanteil, Schwerpunkt, Breite × Höhe) |
| Licht-ROI + Schwelle (an/aus, Hysterese) | `light_on`. Ohne eigenes Licht gibt es pro Ort eine eigene Schwelle |
| Kamera-Einstellungen | feste Belichtung, Gain, Weißabgleich, Drehung/Spiegelung, Auflösung |
| Referenz-Thumbnail | Graustufen ~80×60 (~5 KB) für `scene_match` |
| Status + Zeitstempel | `none` → `calibrated` → `confirmed`, Datum der Kalibrierung und der Bestätigung |

Welche Sensoren ein Profil hat, folgt aus den Funktionen des Presets: `anzucht` ohne WATER_FILL
braucht keine Sensor-ROIs, nur die Licht-ROI und die Pflanzenansicht. `mutter` hat kein Growlight,
dort ist `light_on` der Kamera die einzige Lichtquelle (passt zum Licht-an-Fenster).

**Kalibrier-App (Seite auf dem S3, Bedienung wie die C6-UI)**

1. **Profil wählen.** Die Seite zeigt das aktive Profil des S3, das vom C6 erwartete Preset
   (letztes `expect`, bei Ungleichheit rot) und den Status aller drei Profile. Ein Wechsel läuft
   immer über die Verifikation (siehe „Profilwechsel am S3“). Kalibriert wird immer das Profil,
   auf das gerade gewechselt wird. Die Schritte 2–7 sind der Weg, wenn die Verifikation scheitert
   oder das Profil noch keine Kalibrierung hat.
2. **Livebild** (JPEG im Sekundentakt oder MJPEG) mit fest eingestellter Belichtung. Regler für
   Belichtung und Gain, „Übernehmen“ friert die Werte für das Profil ein.
3. **Auto-Erkennung:** Sie sucht helle, rechteckige Flächen (weiße Sensoren auf schwarzem Tank)
   und schlägt so viele Boxen vor, wie das Preset Sensoren hat. Die Zuordnung geht nach Höhe im
   Bild: oberste = HIGH, unterste = EMPTY. Die Boxen erscheinen als Overlay (Canvas im Browser)
   mit Label und Messwerten.
4. **Korrigieren:** Boxen verschieben, Größe ändern, Labels tauschen. Glanzlichter oder Kabel, die
   als Sensor erkannt wurden, kann man verwerfen.
5. **Licht kalibrieren:** Licht-ROI ziehen, dann „Licht AN messen“ und „Licht AUS messen“. Die
   Schwelle liegt in der Mitte, mit Hysterese. Fehlt die AUS-Messung, gilt ein konservativer Default
   und ein Hinweis erscheint.
6. **Speichern** setzt den Status `calibrated`. Dazu wird das Referenz-Thumbnail aufgenommen.
7. **Testen und bestätigen:** Der Live-Check zeigt jede Box grün oder rot. Empfohlen ist ein
   Abfalltest: einen Sensor kurz abnehmen und schauen, ob die Box rot wird. „Bestätigen“ setzt
   `confirmed` und macht das Profil aktiv. **Erst ab `confirmed` gibt die Kamera Freigaben.**

**Profilwechsel am S3: erst prüfen, dann umschalten**

Ein Wechsel darf nie einfach das Referenzbild tauschen. Hängt die Kamera noch nicht (oder falsch)
am neuen Tank, würde der S3 sonst mit den ROIs des neuen Profils ins alte Bild schauen und melden,
dass alle Sensoren abgefallen sind.

1. „Wechseln auf X“ setzt den Zustand `profile_switching`. Das **alte** Profil bleibt aktiv
   gespeichert, `/check` liefert `error: profile_switching`.
2. Der S3 wertet das aktuelle Bild **mit dem Profil X** aus: `scene_match` gegen das Thumbnail von X,
   und alle ROIs von X müssen ihren Sensor zeigen (Flächenanteil und Schwerpunkt in Toleranz).
   Das passiert über mehrere Frames, z. B. 5 Frames in Folge.
3. **Alles grün:** X wird aktiv, mit Status `confirmed` (die Kamera hängt nachweislich wie bei der
   letzten Kalibrierung von X).
4. **Etwas rot:** Der Wechsel wird **nicht** vollzogen. Die App zeigt das Overlay mit den
   fehlenden ROIs und bietet zwei Wege an:
   - **Neu kalibrieren** (Schritte 2–7 oben, für X). Erst „Bestätigen“ macht X aktiv.
   - **Abbrechen:** zurück zum alten Profil. Dessen Status wird neu geprüft, weil die Kamera
     inzwischen bewegt worden sein kann.
5. Ein Wechsel-Ergebnis „Sensor fehlt“ setzt **nie** den Latch und keinen Abfall-Alarm. Es ist
   ein Kalibrierproblem, keine Aussage über den Tank.
6. Danach muss am C6 das gleiche Preset aktiv sein. Bis dahin gilt `profile_mismatch` mit Alarm.
   Reihenfolge beim Umhängen: Kamera umhängen → am S3 wechseln (Verifikation oder Neukalibrierung)
   → am C6 Preset wechseln → Alarm löst sich.

**Umhängen ohne Profilwechsel erkennen:**
- Bei jedem Check vergleicht der S3 das Bild mit dem Thumbnail des aktiven Profils (`scene_match`).
  Ist der Wert dauerhaft unter der Schwelle (z. B. 5 Checks hintereinander), fällt das Profil auf
  `calibrated` zurück, mit `error: scene_mismatch` und Alarm `CAMERA_MOVED`.
- **Unterscheidung „umgehängt“ / „Sensor abgefallen“:** Passt die Szene als Ganzes nicht, ist die
  Kamera bewegt worden. Dann gibt es keine Aussage über einzelne Sensoren. Passt die Szene, fehlt aber
  eine ROI, ist der Sensor abgefallen oder verrutscht. Das Thumbnail sollte dafür den Tank und die
  Umgebung zeigen und die Sensor-ROIs maskieren, sonst senkt ein abgefallener Sensor selbst den
  `scene_match`.
- Eine Preset-Umschaltung am C6 schaltet den S3 nie um. Sie erzeugt nur `profile_mismatch`, bis
  am S3 ebenfalls gewechselt wurde.

**Folge für den Betrieb:** Nach dem Umhängen laufen bis zur Bestätigung keine Fills, die eine
Kamera-Freigabe brauchen (pH+-Zulauf). Bei Presets ohne `shelly_valid` gilt das auch für alle
Auto-Fills, weil dort das Licht nur über die Kamera erkannt wird. Das ist gewollt (fail-safe) und
steht prominent im Kamera-Text-Sensor der C6-UI.

### Licht-an-Fenster: automatische Fills nur bei Licht

**Regel:** Alle automatischen Fills (Auto-Fill, Auto-Feed, Reservoirwechsel, pH+-Zulauf) starten nur,
wenn `isLightOn()` true ist. Nachts wird nicht gefüllt, also auch nicht ohne Kamera-Bild.
Damit ersetzt diese Regel bei Fills die heutige Sperre `night_mode_enabled_ && isNightModeHours()`.
Diese bleibt für die übrigen Nachtsperren (pH, Feeding) bestehen.

`isLightOn()` im Controller bestimmt den Zustand aus zwei Quellen. Die Shelly-Quelle zählt **nur,
wenn sie gültig ist**:

```
shelly_valid = Lichtsteuerung im aktiven Profil
            && hal_->isShellyEnabled()      // Runtime-Switch "Shelly Integration"
            && hal_->isShellyReachable()    // letzter Poll erfolgreich (vorhanden in hal.h)
```

| Fall | Quelle | Bemerkung |
|---|---|---|
| `shelly_valid` | Sollzustand GrowLight **und** Kamera `light_on` | Beide müssen „an“ sagen. Bei Widerspruch (Shelly an, Kamera dunkel): Alarm `GROW_LIGHT_MISMATCH`, also Lampe defekt oder Shelly hängt. Ein Nebeneffekt: kostenlose Lampenüberwachung |
| sonst (Profil ohne Lichtsteuerung, Shelly-Integration aus oder Shelly nicht erreichbar) | **nur Kamera** `light_on` | Am wahrscheinlichsten läuft eine externe Steuerung (Zeitschaltuhr o. ä.). Der letzte Shelly-Sollzustand wird ignoriert, auch kein Mismatch-Alarm |

- **Wechsel der Quelle** (z. B. Shelly fällt aus) wird einmal geloggt und im Status-Report angezeigt
  („Licht-Quelle: CAM“ / „SHELLY+CAM“). Es ist kein Alarm.
- **Fail-safe:** Kein frisches Kamera-Ergebnis (< 10 min) bedeutet „Licht unbekannt“, also kein
  Auto-Fill. Nur bei `shelly_valid` kann man per Option auf den reinen Shelly-Sollzustand
  zurückfallen (Default: aus).
- **Entprellung:** `light_on` muss z. B. 5 min stabil sein, bevor ein Fill startet. Kurz vor dem
  Licht-aus (konfigurierbar, z. B. 30 min vorher, nur wenn der Zeitplan bekannt ist) startet kein
  neuer Fill.
- **Fill läuft, Licht geht aus:** Der Fill wird normal beendet, nicht abgebrochen. Die Kamera-Freigabe
  wurde beim Start geprüft, die Sensoren stoppen ihn weiter. pH+-Zulauf startet keine weitere Portion.
- **Kamera-Checks nur bei Licht:** Bei Dunkelheit fordert der Controller keine Checks an. Der S3
  antwortet mit `img_ok:false` und ändert den Latch nicht. Dunkel ist kein Fehler.
- **Manuelle Fills** über die Web-UI bleiben jederzeit möglich, nachts mit Warnung im Log.
- **Nachtverbrauch prüfen:** Ein Auto-Fill, das abends ausgelöst würde, wartet bis zum Morgen. Das
  Volumen LOW→EMPTY (~20 L) muss den Verbrauch einer Dunkelphase sicher abdecken. Sonst droht
  EMPTY in der Nacht (Pumpe trocken, Wurzeln). Das wird mit den Logs aus Phase 0 geprüft.

## Phase 5 (empfohlen): Hardware-Überlaufschutz

Ein **4. XKC-Y23-V oder Schwimmerschalter knapp über HIGH** (OVERFLOW). Kostet ~3 €, ist unabhängig
von WLAN und Licht.
- Minimal: als HAL-Binary-Sensor. Ist er ON, wird das Ventil sofort zu geschaltet, Alarm + Latch.
- Besser zusätzlich **elektrisch**: Ein Schwimmer (Öffner) in Serie zur Ventilversorgung stoppt den
  Zulauf auch bei hängender Firmware.

Freier GPIO auf dem C6 nötig (`PINOUT.md` prüfen). Wenn das umgesetzt ist, wird die Kamera von
„Sicherheitsbarriere“ zu „Diagnose“, und die Portionsgröße in Phase 3 kann größer werden.

---

## Phase 0: Vorarbeiten / Messungen

- [ ] **Freibord** über HIGH bis Überlaufkante messen (cm und L). Davon hängen alle Margen ab.
- [ ] Mit `task log` 2–3 echte Fills loggen: Zeit EMPTY→LOW und LOW→HIGH gegen die Rechnung. So
      werden die Zeitfenster-Toleranzen bestimmt und der Durchfluss bei realem Wasserdruck geprüft.
- [x] ~~Prüfen, was der XKC-Y23-V bei **abgezogenem Kabel** liefert~~: Alle drei Pins haben `pulldown: true`, ein abgezogenes Kabel liest also OFF (= kein Wasser), wie ein abgefallener Sensor. 
- [ ] Nachtverbrauch: Wie viel Liter verbraucht der Tank in einer Dunkelphase (Blüte und Wachstum)?
- [ ] Helligkeitsschwelle für `light_on`: Mit Kamera-Prototyp Werte bei Growlight an/aus und bei
      Raumlicht und Tageslicht (falls vorhanden) aufnehmen.
- [ ] Wie stark hebt Leitungswasser den pH bei deiner Lösung? Probe im Eimer: z. B. 10 L Tanklösung
      + 2 L Leitungswasser. Wenn 2 L kaum etwas bewirken, ist pH+ über Zulauf nur bei viel Freibord
      sinnvoll, und Phase 3 muss den Teilwechsel bekommen.

## Umsetzungsreihenfolge und Dateien

| Schritt | Dateien | Risiko |
|---|---|---|
| Phase 1 | `controller.cpp/.h` (Fill-Handler, Hilfsfunktion, Latch), `plantOS.yaml` (on_boot max duration, Reset-Button, Marge-Number), `FSMINFO.md` | gering, behebt Bugs |
| Phase 2 | `controller.cpp` (`checkWaterLevelPlausibility`, Übergangs-Tracking), `CentralStatusLogger.*`, `FSMINFO.md` | gering |
| Phase 3 | `controller.h/.cpp` (State 23 `PH_WATER_DOSING`, Dispatch, PSM-Recovery: Ventil zu), LED-Behavior, Switch + Numbers in YAML, `FSMINFO.md` | mittel, neue FSM-Pfade |
| Phase 4a | S3-Firmware: Check pro Profil, Kalibrier-App, Profilspeicher, `scene_match`, verifizierter Profilwechsel, Fehlercodes `camera_node/` (`camera.yaml`, `components/`), `docs/camera-protocol.md`, Taskfile `cam:*`, AGENTS.md-Abschnitt | mittel, **Firmware fertig 2026-12-29**, Kalibrierung offen |
| Phase 4b | `plantos_hal` (Camera-Request im Worker, DI, Preset als `expect`), Controller-Gate, Alarme `CAMERA_PROFILE_MISMATCH` / `CAMERA_MOVED`, `isLightOn()`, Kamera-Text-Sensor | mittel, **Abfrage und Alarme im Code 2026-12-29**, nicht geflasht; Gate und `isLightOn()` offen |
| Phase 5 | `plantos_hal` (Overflow-Sensor), Controller-Interlock, Verdrahtung | gering |

Übergang bis zur Kamera: `isLightOn()` kann schon in Phase 1 kommen. Bei `shelly_valid` nutzt es dann
den GrowLight-Sollzustand, sonst die Night-Mode-Stunden. Die Kamera-Quelle wird in Phase 4 ergänzt.

Phase 1 und 2 lohnen sich **sofort**, unabhängig von pH+ und Kamera: Das Auto-Fill kann heute schon
überlaufen, wenn HIGH abfällt.

## Offene Fragen

1. Freibord über HIGH?
2. Ist der Tank durchscheinend, oder ist ein Schauglas möglich (Kamera liest Pegel)?
3. Teilwechsel für pH+ bei vollem Tank gewünscht (braucht Abpump-Kalibrierung)?
4. ~~Kamera-Firmware: ESPHome (A) oder ESP-IDF (B)?~~ A, entschieden 2026-12-29.
5. Gibt es einen freien GPIO für einen Overflow-Sensor (Phase 5)?
6. ~~Presets: Stand der Umsetzung?~~ Umgesetzt im Overhaul (Nov 2026).
7. Hat `anzucht` Wasserstandssensoren? Davon hängt ab, ob das Kamera-Profil Sensor-ROIs braucht.
