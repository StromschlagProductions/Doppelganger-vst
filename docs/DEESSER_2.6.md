# De-Esser 2.6: Dosierung, Erkennungsbereich und Prüfung

## Geänderte Verarbeitung

Die bisherige Variante begrenzt die Shelf-Absenkung auf `3 + 11 × Stärke` dB. Dadurch kann auch eine sehr kleine, aber von null verschiedene Stärke bei scharfen Zischlauten bereits mehrere dB absenken. Neue Instanzen verwenden `14 × Stärke` dB; 0 % bleibt neutral. Die Oberfläche zeigt den resultierenden Höchstwert direkt in dB (0–14 dB), statt zwei unterschiedlich deutbare Prozentkennlinien zu zeigen. Ein alter Hostwert von 10 % wird deshalb wahrheitsgemäß als 4,10 dB Maximum angezeigt. Erst manuelles Verstellen des dB-Reglers aktiviert die neue Kennlinie und rechnet den gewünschten dB-Wert in den weiterhin kompatiblen Hostparameter um. Bloßes Öffnen, Laden und Hostautomation schreiben den Modus nicht um. Bei der neuen Kennlinie begrenzt ein verkleinertes Maximum auch die noch ausklingende Regelhüllkurve; vorherige stärkere Eingriffe dürfen nicht als neuer aktueller Wert fortbestehen. Die Erkennung vergleicht weiterhin die Energie im ausgewählten Höhenband mit dem tiefen Stimmbereich. Zusätzlich wird die Bandbedeutung gegen die gesamte Signalenergie geprüft: unter 2 % Bandanteil kein Eingriff, von 2 bis 10 % sanfter Übergang zur vollen Erkennungswirkung. Dadurch sollen weit außerhalb des Erkennungsbereichs liegende Anteile die Erkennung weniger über Filterflanken auslösen.

Die automatische Analyse beurteilt die gelernten Sprachabschnitte wie bisher nach Höhenanteil, spektraler Flachheit, Dauer und vorhandenen stimmhaften Vokalen. Der Orientierungswert von −12 dB ist eine festgelegte technische Heuristik, kein Beweis eines idealen Stimmklangs. Die neue automatische Wahl korrigiert die Hälfte der gemessenen Überhöhung über diesen Wert. Sie sucht zunächst grob und verfeinert dann auf ganze Prozentpunkte. Der Schutz gegen eine gemessene Vokalabsenkung über 0,3 dB im Lernmaterial und die automatische Obergrenze von 60 % bleiben erhalten. Unauffälliges Material erhält Stärke 0. Bei unzureichenden Daten wird in der neuen Variante ebenfalls Stärke 0 gesetzt; manuelles Nachstellen bleibt möglich.

Eine versuchsweise pauschale Sperre für sehr regelmäßige hohe Töne wurde verworfen: Auch ein pfeifender S-Laut kann schmalbandig sein. Ein Sinustontest allein ist deshalb kein valider Nachweis phonetischer Fehlentscheidungen.

## Bedienung und Messpunkt

BEREICH besitzt eine untere Grenze von 3–10 kHz und eine obere Grenze von 3,5–20 kHz mit mindestens 500 Hz Abstand. Intern wird die obere Grenze zusätzlich auf 45 % der Abtastrate begrenzt. Die Grenzen bestimmen die Erkennung, nicht einen ausschließlich darin wirkenden Audio-EQ. Die Absenkung erfolgt weiter durch einen dynamischen Höhen-Shelf.

VORHÖREN spielt das tatsächlich für die Erkennung gefilterte Signal vor der Absenkung um 18 dB verstärkt ab. Ein eigener Abhör-Spitzenschutz begrenzt die verstärkte Vorschau. Die normale Erkennung, Grundverstärkung und Regelung werden dadurch nicht verändert; nach dem Ausschalten bleibt keine Vorschau-Absenkung im normalen Ausgang zurück. LISTEN spielt die Differenz zwischen unbehandeltem und abgesenktem Signal. Die GUI schaltet beide Hörmodi gegenseitig aus. Bei gleichzeitig automatisierten Hörmodi hat VORHÖREN Vorrang. Beide sind aus den normalen Analyse-/Kalibrierungsrendern ausgeschlossen.

Ein waagerechtes grünes Farbband ersetzt die bisherige Spektrumkurve. Die Frequenz bestimmt nur die horizontale Position; die Stärke des Hinweises bestimmt ausschließlich die Farbintensität, niemals die Balkenhöhe. Ausgewertet werden Dritteloktav-Bänder im Signal nach Angleichung und Fein-EQ, vor De-Esser und Grundverstärkung. Ihre Energie wird mit dem Stimmbereich von 100–3000 Hz verglichen; ein zusätzlicher Anteil an der Gesamtenergie unterdrückt entfernte FFT-Leckanteile. Eine absolute Untergrenze blendet sehr leise Signale aus. Das ist eine Anzeige möglicher Zischanteile, keine gesicherte phonetische Klassifikation und keine Darstellung der tatsächlich ausgeführten Absenkung.

Die Grenzen und die De-Esser-Stärke bestimmen die Farbhinweise nicht: Auch außerhalb der Auswahl bleiben mögliche Zischanteile gedimmt sichtbar. FFT und kurze farbliche Nachleuchtzeit laufen auf der Oberfläche. Stereoenergien bleiben kanalgetrennt erhalten und werden für die Anzeige gemittelt. LISTEN und AN stehen oben gleich groß; die kleinere Bereichsvorschau steht darunter.

## Grenzen der Bewertung

Die automatische Erkennung und Dosierung beruhen auf technischen Heuristiken. Sie garantieren weder einen idealen Stimmklang noch die Gleichwertigkeit mit anderen De-Essern. Für eine breitere klangliche Abnahme sind weitere Sprecher, pfeifende, rauschende und stimmhafte Zischlaute sowie Hörvergleiche erforderlich.

## Regressionen und Kompatibilität

- Neue Tests prüfen den neutralen Nullpunkt, feine kleine Stärkewerte, monotone Dosierung, schmalbandige hohe Testsignale, den Einfluss der oberen Grenze, getrennte Hörwege, Differenz-Additivität und Unabhängigkeit von Blockgrößen bei 22,05/44,1/48/96/192 kHz.
- Zusätzliche Lernfälle prüfen helle tiefe und hohe Stimmen, unauffällige und scharfe S-Laute sowie den Vokalschutz.
- GUI-/Prozessortests prüfen beide Bereichsgriffe, direkte Eingaben, Automation, gegenseitiges Ausschalten der Hörmodi, Zustandssicherung und Kalibrierungsinvalidierung.
- Das Farbband wird auf den korrekten Messpunkt, Frequenzposition, Pegelunabhängigkeit oberhalb der absoluten Untergrenze, Unterdrückung eines reinen Stimmbereich-Testtons und gegenphasige Stereoanteile geprüft.
- Zusätzliche Tests prüfen 10 % = höchstens 1,4 dB in der neuen Kennlinie, das Reduzieren einer bereits aktiven starken Absenkung, hörbare Bereichsvorschau, deren Spitzenbegrenzung und die Rückkehr zum unveränderten normalen Ausgang.
- Bestehende Zustände ohne die drei neuen Parameter laden obere Grenze 12 kHz, VORHÖREN aus und die bisherige Dosierung. Neue Hostparameter stehen am Ende. Die gespeicherten Lautheitsprüfungen werden um die neutralen zusätzlichen Werte ergänzt.
- Es wird keine neue Audiolatenz hinzugefügt.
