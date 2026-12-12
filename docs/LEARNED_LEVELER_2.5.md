# Lernender Leveler: Verfahren und Prüfgrenzen

Die vorhandene Grundverstärkung berechnet weiterhin die Differenz zwischen Ziel und gelernter integrierter Lautheit einschließlich der bisherigen EQ-/Kalibrierkorrekturen. Die Erweiterung betrifft den langsamen Gain-Rider danach. Die Steuerung benötigt weder Lookahead noch zusätzliche Latenz, Sperren oder Speicheranforderungen im Audiopfad.

## Messung

Der Learner wertet vorhandene K-gewichtete 400-ms-Leistungsblöcke im Abstand von 100 ms aus. Nützliche Beobachtungen müssen über −70 LUFS und über integrierter Lautheit minus 10 LU liegen. Weniger als 40 solche Beobachtungen ergeben keinen neuen Vorschlag. Das ist keine Spracherkennung und kein Qualitätsurteil.

Der Abstand des 10. bzw. 90. Perzentils vom mittleren aktiven Pegel bestimmt getrennte Bereiche. Eine LU bleibt unberücksichtigt; der verbleibende Abstand wird mit 0,7 gewichtet. Automatische Vorschläge sind auf +4/−6 dB begrenzt und werden auf Viertel-dB gerundet. Im Detailfenster sind manuell bis +10/−10 dB möglich. Der vorhandene Leveler-Stärkeregler multipliziert diese Bereiche: 50 % nutzt ihre Hälfte, 0 % deaktiviert den Rider.

Eine klar abgesetzte Gruppe leiser Blöcke darf einen vorsichtigen Hintergrundabstand bestimmen. Ohne mindestens acht leise Beobachtungen und mindestens 10 LU Trennung bleibt es bei 16 dB unter dem Ziel. Die Schwelle verschiebt sich mit dem Ziel, statt bei einer anderen Aufnahmeverstärkung oder einem anderen Zielwert an einer unpassenden absoluten Grenze zu bleiben.

Starke Änderungen benachbarter aktiver Blöcke verlängern die Glättung. Die automatische Anhebezeit liegt zwischen 1,5 und 3 Sekunden, die Absenkzeit zwischen 0,8 und 1,4 Sekunden. Schnelle Silbenschwankungen sollen nicht zu schneller Lautstärkeregelung führen. Das Verfahren ist eine begrenzte Heuristik und keine Nachbildung eines kommerziellen Prozessors.

## Wiedergabe und Kompatibilität

Der Rider hat eine LU Ruhebereich um den typischen Pegel. Eine Hysterese von ±1 LU um die Hintergrundschwelle hält die Steuerung bei leisen Anteilen ruhig. Unterhalb bleibt die gewünschte Verstärkung stehen, während der bestehende zweite Glätter ausläuft. Es gibt keine zusätzliche Absenkung des Audios und keine Lautklassifizierung: Eine leise Silbe kann unter die Schwelle fallen und bleibt trotzdem im Ausgangssignal.

Die sechs neuen Host-Parameter werden gemeinsam in den Kalibrierschlüssel aufgenommen; die Abtastrate bleibt dessen letzter Eintrag. Neue Wiedergabe und Hintergrundnachmessung erhalten dieselben Werte. Fehlende Parameter aus alten Zuständen werden ausdrücklich zurückgesetzt, auch beim Laden in eine vorher bereits neu gelernte Instanz. Ein gültiger abtastratenbezogener 2.3-/2.4-Kalibrierschlüssel kann für den deaktivierten neuen Modus um dessen neutrale Parameter ergänzt werden. Alte Zustände ohne Abtastrate werden weiterhin nicht als geprüft behandelt.

## Prüfungen

`tests/test_leveler.cpp` prüft die Invarianz der Vorschläge bei 24 dB anderem Aufnahmepegel, ruhige Abschnitte, getrennte Regelgrenzen, Schwellen-Halten ohne Gate, 44,1/48 kHz, Blockgrößenunabhängigkeit und inaktives Verhalten der neuen Parameter im bisherigen Modus. Die Prozessorprüfungen decken Aktivierung durch AUTO, unveränderte EQ-Profile, Zustandsrundreisen, Offline-Invalidierung der Lautheitsbestätigung und das Laden alter Parameterzustände ab. Die bestehende Suite prüft weiterhin Nachmessung, Stereo, Speicherzugriffe und Nebenläufigkeit.

Die Tests belegen technische Eigenschaften. Natürlichkeit, erhaltene schauspielerische Dynamik und ein Vorteil gegenüber einer anderen Kette müssen an echten Sprachaufnahmen bei gleicher Ausgangslautheit beurteilt werden. Die drei früher hochgeladenen Referenz-WAVs sind in der jetzigen Umgebung nicht verfügbar. Es werden keine Ersatzkurven aus künstlichen Stimmen in das Plugin übernommen.

## Bisher gemessene Ergebnisse

Synthetische Sprachpassagen mit Pegelwechseln: Bei 44,1 und 48 kHz wurden eine normale und dieselbe um 24 dB abgesenkte Aufnahme geprüft. Die Nachmessung ergab jeweils −23,022 LUFS, die unabhängige Wiedergabemessung −23,021 LUFS. Der identische Ausgangspegel beruht auf der Grundkorrektur; die Dynamikvorschläge bleiben bei der Pegeländerung gleich. Das ist keine Bewertung natürlicher Sprache.

Ein zusätzlicher Vergleich mit dem unveränderten DSP aus Version 2.4 (Commit `a9a381976e3bbcba40d345ac2ae28046fb982b92`) lieferte im bisherigen Modus für Stereo bei 44,1/48 kHz identische Float-Samples. Geprüft wurden Lowcut, EQ, De-Esser, konstante Grundverstärkung und Leveler mit 137 Samples Blockgröße. SHA-256 beider Ausgabedateien: `39f05c619df9885381a2cc23f4ffed3345cabdda355cca32dafe3de156e84214`.
