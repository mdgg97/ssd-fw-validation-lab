# Testkonzept – Firmware-Validierung SSD-Controller (Simulation)

| | |
|---|---|
| Testobjekt | `libssdsim` Firmware-Stand 1.3.0 (NAND-Modell, FTL, NVMe-Frontend) |
| Dokumentversion | 1.0 |
| Sprache der Testfälle | Englisch (Code), Konzept auf Deutsch |

## 1. Ziel

Nachweis, dass die Controller-Firmware

1. das NVMe-Protokoll (Teilmenge) spezifikationskonform umsetzt,
2. **keine Daten verliert oder verfälscht**: weder im Normalbetrieb noch bei Stromausfall, Bitfehlern oder defekten Blöcken,
3. den Flash-Speicher gleichmäßig abnutzt und am Lebensende kontrolliert in den Read-only-Modus wechselt,
4. ihren Zustand über SMART-Daten und Traces nachvollziehbar meldet.

## 2. Testgegenstand und Abgrenzung

**Im Umfang:** NVMe Admin-Befehle (Identify, Get Log Page/SMART) und I/O-Befehle (Read, Write, Flush, Dataset Management), FTL (Mapping, Garbage Collection, Wear Leveling, Bad-Block-Management, Read Reclaim, Mount/Recovery), ECC (Hamming SECDED) und CRC-Ende-zu-Ende-Schutz.

**Nicht im Umfang:** PCIe-Transport, mehrere Queues/Namespaces, Performance auf realer Hardware, thermisches Verhalten. Die Zeiten sind simuliert und dienen nur dem Vergleich zwischen Firmware-Ständen.

## 3. Teststufen

| Stufe | Werkzeug | Inhalt | Laufzeit |
|---|---|---|---|
| Unit-Test | C, eigenes Mini-Framework (`tests/unit`) | ECC (alle 1- und 2-Bit-Fehler), CRC, NAND-Regeln, FTL-Grundfunktionen | < 1 s |
| Unit-Test mit Sanitizern | ASan + UBSan | Speicherfehler, undefiniertes Verhalten | < 5 s |
| Statische Analyse | `-Wall -Wextra -Werror -Wconversion`, cppcheck, gcc + clang | Code-Qualität | < 30 s |
| Systemtest | pytest über ctypes (`tests/system`) | Black-Box über NVMe-Befehle, White-Box über Debug-Schnittstelle | ca. 8 s |
| Validierungskampagne | `tools/run_campaign.py` | 8 charakteristische Workloads mit Traces und KPIs | ca. 5 s |
| Stresstest | `tools/stress_spo.py` | 600 zufällige Läufe mit kombinierten Fehlermodellen | ca. 1 min |

## 4. Teststrategie

* **Referenzmodell (Test-Orakel):** `ReferenceModel` kennt für jede LBA den erwarteten Inhalt. Nach einem Stromausfall sind für die LBAs des unterbrochenen Befehls genau zwei Zustände zulässig: alt oder neu. Das Modell löst diese Unsicherheit beim nächsten Lesen auf.
* **Selbstbeschreibende Testdaten:** Jede Seite enthält LBA und Generation im Klartext (`pattern(lba, gen)`). Ein Vergleichsfehler zeigt sofort, *welche* Schreiboperation die falschen Daten geliefert hat (z. B. „expected gen=1, got gen=2“ = veraltete bzw. neuere Kopie).
* **Fehlerinjektion (Fault Injection)** auf NAND-Ebene:
  * Stromausfall bei der n-ten Program-/Erase-Operation (zerrissene Seite, teilweise gelöschter Block),
  * Program- und Erase-Fehler (Grown Bad Blocks), Werks-Bad-Blocks,
  * persistente Bitfehler an definierter Position (Retention),
  * transientes Leserauschen, das mit der Abnutzung zunimmt.
* **Kombinierte Fehlermodelle:** Einzelne Fehlerarten werden gezielt *gemeinsam* injiziert, z. B. Stromausfall + Leserauschen + Program-Fehler. Genau diese Kombination hat Fehler #1 aufgedeckt (siehe `FINDINGS.md`).
* **Grenzwertanalyse:** LBA-Bereich (letzte LBA, erste ungültige, Überlauf eines 64-Bit-SLBA), MDTS, Puffergrößen.
* **Reproduzierbarkeit:** Alle Zufallsquellen haben feste Seeds. Jeder Fehlschlag lässt sich mit Seed und Trace exakt wiederholen.
* **White-Box-Prüfungen:** Nach jeder Verifikation wird die Konsistenz von L2P, P2L und den Valid-Zählern geprüft (`sim_debug_consistency`).

## 5. Testfallkatalog und Rückverfolgbarkeit

| ID | Anforderung | Testfall(e) | Datei |
|---|---|---|---|
| TC-CMD-01…02 | Identify liefert korrekte Controller- und Namespace-Daten | `test_identify_*` | `test_nvme_commands.py` |
| TC-CMD-03…04 | Schreiben/Lesen 1–64 Blöcke, ungeschriebene LBAs = 0 | `test_write_read_roundtrip`, `test_unwritten_lba_reads_zeros` | 〃 |
| TC-CMD-05…07 | MDTS, LBA-Grenzen, keine Seiteneffekte abgewiesener Befehle | `test_mdts_limit`, `test_lba_range_boundaries`, `test_out_of_range_write_has_no_side_effects` | 〃 |
| TC-CMD-08…11 | Ungültige NSID, Opcode, Puffer, Log-ID → korrekter Statuscode | `test_invalid_*`, `test_buffer_too_small`, `test_unsupported_log_page` | 〃 |
| TC-CMD-12…17 | CID-Echo, Flush, Deallocate (atomar validiert), Not-Ready, SMART-Zähler | diverse | 〃 |
| TC-DI-01…06 | Datenintegrität: sequentiell, zufällig (5× Kapazität), Power-Cycle, Leserauschen, Trim-Mix, Hot-LBA | `test_*` | `test_data_integrity.py` |
| TC-PL-01 | Stromausfall an zufälliger Stelle (40 Seeds) | `test_random_power_loss_during_writes` | `test_power_loss.py` |
| TC-PL-02…04 | Stromausfall während GC, Serie von 100 Ausfällen, während Block-Erase | diverse | 〃 |
| TC-PL-05…06 | Not-Ready bis Power-On, Stromausfall + Leserauschen | diverse | 〃 |
| TC-PL-07 | **Regression Fehler #1:** grenzwertige Seiten werden beim Mount aufgefrischt | `test_mount_scrubs_marginal_pages` | 〃 |
| TC-ME-01…05 | ECC-Korrektur (Daten + Metadaten), Media Error bei 2-Bit-Fehler, Read Reclaim | diverse | `test_media_errors.py` |
| TC-ME-06…09 | Program-/Erase-Fehler, Werks-Bad-Blocks, BBT nach Power-Cycle | diverse | 〃 |
| TC-ME-10…11 | Erschöpfung der Spare-Blöcke und Lebensende → Read-only ohne Datenverlust | `test_spare_exhaustion_enters_read_only`, `test_endurance_wear_out` | 〃 |
| TC-WL-01…03 | Statisches/dynamisches Wear Leveling, Write Amplification | diverse | `test_wear_leveling.py` |

## 6. Testumgebung

* Linux (Ubuntu), gcc 13 / clang, Python ≥ 3.10, pytest
* Prüfling als Shared Library `build/libssdsim.so`, angebunden per `ctypes` (`harness/ssdsim`)
* CI: GitHub Actions (`.github/workflows/ci.yml`), Ergebnisse als Artefakt: JUnit-XML, Traces, HTML-Dashboard

## 7. Eingangs- und Abnahmekriterien

**Eingang:** Build ohne Warnungen (gcc und clang, `-Werror`), Unit-Tests grün.

**Abnahme (Exit-Kriterien) für einen Firmware-Stand:**

| Kriterium | Grenzwert |
|---|---|
| Unit-, Sanitizer- und Systemtests | 100 % bestanden |
| Datenintegritätsverletzungen | 0 (auch im Stresstest mit 600 Läufen) |
| Statische Analyse | 0 Befunde |
| Write Amplification (Random Overwrite, volles Laufwerk) | < 6 |
| Erase-Count-Spreizung Hot/Cold mit statischem WL | ≤ 24 |
| Write-Latenz p99 im GC-Dauerbetrieb (Trace-Gate) | ≤ 40 ms (simuliert) |
| Unerwartete Fehlerstatus im Trace (GC-Workload) | 0 |

## 8. Kennzahlen (KPIs) im Dashboard

Bestandene Testfälle, bestandene Workloads, Anzahl überstandener Stromausfälle, Write Amplification, Latenz-Perzentile (p50/p95/p99/max) je Befehl, GC- und WL-Läufe, korrigierte Bits, Media Errors, Bad Blocks, Verteilung der Erase Counts, Latenzverlauf (GC-Spitzen sichtbar).

## 9. Fehlermanagement

Jeder gefundene Fehler wird in `docs/FINDINGS.md` dokumentiert: Beobachtung, Reproduktion (Seed, Trace-Auszug), Ursachenanalyse, Korrektur, Regressionstest. Ein Fehler gilt erst als behoben, wenn ein Regressionstest existiert, der **ohne** die Korrektur fehlschlägt.

## 10. Risiken und Gegenmaßnahmen

| Risiko | Gegenmaßnahme |
|---|---|
| Seltene Fehler werden von festen Seeds nicht gefunden | Zufallsbasierter Stresstest mit vielen Seeds, kombinierte Fehlermodelle |
| Testorakel ist selbst fehlerhaft | Orakel unabhängig von der Firmware (Python), selbstbeschreibende Daten, White-Box-Konsistenzprüfung |
| Simulation weicht von realer Hardware ab | Bekannte Grenzen sind in `ARCHITECTURE.md` dokumentiert. Die Schnittstelle `SSD` ist so gekapselt, dass dieselben Tests gegen ein echtes Gerät (z. B. über `nvme-cli`) laufen könnten |
