# Spurvorbereitung: fester Trim und optionale Dynamik

## Ziel

Das Plugin dient der Vorbereitung einzelner Hörspiel-Sprecherspuren. Eine Lautheitsmessung zur Ermittlung einer konstanten Verstärkung ist keine laufende Kompression. Das Arbeitsziel von standardmäßig −23 LUFS ist änderbar und keine Vorgabe für jede Einzelspur. Die fertige Mischung erhält ihre eigene Dynamikbearbeitung und gegebenenfalls formatabhängige Lautheitsvorgaben.

## Feste Verstärkung und Spitzenreserve

Die bisherige Vorhersage aus gelernter integrierter Lautheit, Kanälen, EQ und gewähltem Ziel bleibt erhalten. In der neuen Arbeitsweise ist die statische Verstärkung zusätzlich nach oben begrenzt. Vor der Lautheitsnachmessung rendert der Worker den gespeicherten Rohmitschnitt durch Lowcut, Match-EQ, Fein-EQ und De-Esser bei neutralem Trim, ohne Leveler und ohne Spitzenschutz. Die maximale True-Peak-Schätzung beider Kanäle wird ermittelt.

Die feste Obergrenze ist `−1 dBTP − gemessener Peak − maximal erlaubte positive Leveler-Verstärkung`, auf den unterstützten statischen Bereich begrenzt. Sie hängt vom Material und von den Einstellungen ab, nicht von einem intern fest angenommenen Lautheitsziel. Der Audiopfad verwendet das kleinere Ergebnis aus gewünschter statischer Verstärkung und dieser Obergrenze. Die anschließende Nachmessung prüft die tatsächliche Kette und beendet die Zielsuche, wenn die Spitzenreserve weitere Anhebung ausschließt. Sie meldet die tatsächlich erreichte Lautheit und die Begrenzung durch Spitzenreserve.

Die Messung verwendet den vorhandenen True-Peak-Schätzer, nicht einen neuen zertifizierten Mastering-Limiter. Die optionale Sample-Spitzenbegrenzung ist separat und bleibt bei neuen Instanzen aus. Auch bei eingeschaltetem Schutz wird das Ziel im neuen Modus nicht durch zusätzliche Begrenzung erzwungen. Unbekannte spätere Peaks sind durch die Messung eines begrenzten Lernmitschnitts nicht abgedeckt.

Bis eine neue Instanz eine gültige Spitzenmessung besitzt, darf der Trim keine positive Verstärkung anwenden. Negative Grundkorrekturen sind möglich. Eine gemessene Obergrenze wird mit dem Profil gespeichert. Zieländerungen berücksichtigen sie auch nach erneutem Laden; eine neue bestätigte Ausgangsmessung benötigt weiterhin den Lernmitschnitt.

## Pausen und Einsätze

Der bisherige 400-ms-Energieglätter bleibt für den langsamen Leveler erhalten. Zusätzlich läuft eine 40-ms-Aktivitätsmessung nach der Grundverstärkung. Sie steuert im neuen Modus die bestehende Hysterese um die Untergrenze der Nachregelung. Bei inaktivem Signal bleibt der Regelwert stehen; der zweite 300-ms-Glätter darf auslaufen. Der Audioweg wird niemals gegatet.

Eine Aufwärtsbewegung beginnt nach einem neuen Einsatz erst nach 600 ms zusammenhängender Aktivität. Dadurch fordert die noch aufbauende lange Messung nach einer Pause nicht sofort neue Anhebung an. Abwärtsbewegungen werden nicht durch diese zusätzliche Wartezeit blockiert. Die langsamen Anhebe-/Absenkzeiten und begrenzten Bereiche bleiben erhalten. Das ist eine begrenzte Energiesteuerung, keine zuverlässige Unterscheidung zwischen beabsichtigtem Flüstern und einem Aufnahmepegelproblem. Der Leveler ist deshalb eine bewusste Zusatzfunktion und bei neuen Instanzen aus.

## Zustand und Kompatibilität

Zwei neue Hostparameter werden ausschließlich angehängt: `preparation` und `guardMode`. Der Default des bestehenden Leveler-Parameters ist für neue Instanzen null. Geladene Werte und bisherige Hostindizes bleiben erhalten. Ein Zustand ohne die beiden Parameter erhält `preparation=0` und `guardMode=0`: der bisherige Signalweg, einschließlich alter Automationen der Autopilot-Kopplung. Der neue Spitzenschutz-Schalter schreibt ausdrücklich Aus oder An. Nach neuem Lernen wird die neue Vorbereitung aktiviert und ein bisheriger Schutz-Zustand als ausdrückliche Auswahl übernommen.

Die Kalibrierschlüssel werden um neutrale Werte vor dem Abtastrateneintrag ergänzt. Frühere Migrationsfälle für Leveler und De-Esser berücksichtigen diese zusätzlichen Endfelder. Gemessene Trim-Obergrenze und deren Gültigkeit werden im Profil gespeichert. Ein neuer Zustand ohne belastbare Spitzenmessung erhält keine gültige Lautheitsbestätigung. Bei Regleränderungen nach dem Projektladen wird die ungültige Kalibrierkorrektur im Echtzeitpfad ebenso verworfen wie beim Offline-Rendern.

## Prüfung

- Konstante Verstärkung ohne Leveler, Zieländerung ohne neues Lernen und Begrenzung des festen Trims.
- Ein identisches Dauersignal vor und nach einer Pause darf im neuen Modus keine zusätzliche Anhebung über 0,1 dB mitnehmen; echte leise und laute Signalabschnitte werden weiterhin begrenzt nachgeregelt, leise Ausklänge bleiben offen.
- Headroom-bedingt unerreichbare Ziele werden ohne versteckte Limiter-Reduktion gemeldet; unabhängige Wiedergabe stimmt mit der gemessenen Lautheit überein.
- Mono und Stereo einschließlich gegenphasiger Anteile, 44,1/48/96/192 kHz.
- Neue Defaults, GUI ohne Parameter-Rückschreiben, gezieltes Ein-/Ausschalten des Spitzenschutzes, geladene alte Projekte und gültige alte Kalibrierschlüssel.

Diese technischen Prüfungen sind keine allgemeine klangliche Abnahme einer Kompressorkette oder eines fertigen Hörspielmixes.
