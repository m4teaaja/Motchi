# Motchi: Handoff an den neuen Orchestrator

**Stand: 2026-12-06.** Diese Datei ist absichtlich lokal und uncommitted. Nicht committen oder pushen.

## Auftrag und Owner-Vorgaben

Du bist Lead-Orchestrator für Motchi. Prüfe den Zustand, berichte dem Owner zuerst knapp und führe danach den freigegebenen Blocker- und Defektauftrag weiter. Keine neue Produktarbeit außerhalb dieses Auftrags erfinden.

- Lead: Sonnet 5.5. Luna (`gpt-6-luna`) bearbeitet den kritischen Pfad; Haiku 5.5 unabhängige Pakete, Tests, kleine Fehlerbehebungen und CI. Sol (`gpt-6.2-sol`) ist unabhängiger Reviewer. Reviewer dürfen parallel zu Implementierungen arbeiten, aber niemand reviewt eigene Änderungen.
- Höchstens zwei gleichzeitig implementierende Agenten. Getrennte Worktrees und nicht überlappende Dateien; keine Contract-Änderung ohne Steward und Consumer-Review. Agenten delegieren nicht selbst. Keine Astra-Modelle.
- Codex- und Claude-Verfügbarkeit vor jeder Zuteilung live prüfen. Wenn ein gewünschtes Modell nicht verfügbar ist, Arbeit sichern und dem Owner melden; keine Rollen oder Grenzen stillschweigend ändern.
- Knapp und auf Deutsch berichten. Zuerst eine kurze Bestandsaufnahme an den Owner, danach gezielte Arbeit. Keine Agenten starten, bevor Arbeitsumfang, Start-SHA, Dateien und Abnahme feststehen.

## Verbindlicher Auftrag

Der Owner entschied am 2026-12-05, die zehn Probleme im [Blocker- und Defektplan](docs/BLOCKER_CAMPAIGN.md) abzuarbeiten. Dieser Plan auf `codex/integration-trial-s05-s08` ist der aktuelle Prioritätsrahmen. Vor jedem nächsten Paket dessen Status, neuere Handoffs, CI und laufende Arbeiten prüfen; die untenstehenden Werte sind nur der verifizierte Snapshot vom 2026-12-06.

- OD-01/First-Trust bleibt bis vor breiter Veröffentlichung vertagt. Keine weitere Bootstrap-Recherche. Die dokumentierte geschlossene Beta ist ausschließlich für einzeln ausgewählte Tester vorgesehen. Das bekannte JDWP-Erstvertrauensrisiko bleibt offen; Public/Stable bleibt BLOCKED. Keine anderen Sicherheitsanforderungen oder Gates werden dadurch gelockert.
- Keine allgemeinen Audits, keine Wiederholung unveränderter bestandener Tests außerhalb von Integrationsgrenzen, keine neuen Features, keine unfreigegebenen Hooks und kein Gate-Bypass. Wiederholtes REWORK erfordert Root-Cause-Analyse statt einer weiteren identischen Fixrunde. PASS nur mit belastbarer, artefaktgebundener Evidenz.
- Fertige Korrekturen werden nach Review und exakter Verifikation zeitnah in den Integrationskandidaten überführt. Lokale Host- oder Sandbox-Blockaden getrennt von Produktfehlern ausweisen.

## Projektzustand am 2026-12-06

- Hauptcheckout: `main` bei `ceef71955c6612724e297537649b522ffc653d3c`, genau einen Commit hinter lokal bekanntem `origin/main` `2371bd5e580bc34a10edc034de39a656cf02f1cf`. Der Remote-Commit ergänzt ausschließlich die README-Owner-Entscheidung zum geschlossenen Beta-Risiko. Nicht direkt nach `main` pushen oder mergen. Vor Arbeit Remotezustand erneut prüfen; seit der letzten Fetch-Aktualisierung kann er abweichen.
- Aktueller Integrationskandidat: `codex/integration-trial-s05-s08` bei `3bb18331ad01accb329cba1d0ebbfff3d440ad7b`; entspricht `origin/codex/integration-trial-s05-s08`. Zugehöriger Worktree: `%USERPROFILE%\Documents\Motchi-worktrees\integration-trial-s05-s08`. Bei der Prüfung war dort nur `tests/security/packaging/__pycache__/` untracked. Nicht blind löschen; Herkunft und Eigentümer zuerst klären.
- Das Owner-Dashboard steht in `docs/BLOCKER_CAMPAIGN.md` im Kandidatenbranch. Die zehn Themen sind dort priorisiert. Snapshot nach Kampagnen-ID: **#3** Go-Helper CFG/CET **FAIL**; nativer Verifier nur test-only, Pipe-V2-Lifecycle-Komponente noch nicht im Kandidaten. **#4** Native Trust-State-Dauerhaftigkeit und MOT-004 **OPEN**; Startup-Load vorhanden, Dauerhaftigkeit nicht qualifiziert; MOT-004-Messungen laufen, danach Ablauf der TUF-Rollen beim Laden. **#8** DS-08 nur **PARTIAL**; zehn Restartfälle lokal signiert reviewed, Marker/Record-Verweigerung, Power-Loss und Symlink/Owner-Fixtures offen oder hostseitig BLOCKED. **#6** CE-10 geschlossen im Kandidaten. **#5** Reproduzierbare Builds auf einem Rechner **PASS**, Zweitrechner/Hosted-Vergleich NOT_RUN; Symbol-Archivwerkzeug offen. **#7** S13-B-Gate nur für synthetischen Umfang geschlossen, kein Game-Host. **#9** D3D12 Device-Removal-Test in Arbeit. **#10** Testschuld größtenteils geschlossen; Desktop-Host-Input-Bypass-Pfade teils ungetestet. **#1** OD-01 vertagt/BLOCKED. **#2** Minecraft-H2-Spezifikationsentwurf geprüft; kein Hook freigegeben. Owner liest den Entwurf; Steward muss die Zerstörung des Fensters während Quarantäne entscheiden. Erst nach Owner-Annahme den synthetischen Harness beginnen.
- Separates S07-Ergebnis: `codex/s07f-expiry-cleanup-audit` (`ee47fdf`) dokumentiert SVC-07g Pakete 1–5 mit Provider-Sign-off. Nicht als integriert oder publiziert voraussetzen, bis Branch, Review, Status und Candidate-Ancestry live geprüft sind.
- Native State-Store-Arbeit liegt u. a. auf `codex/s05-native-state-schema`, `codex/s05b-native-state-codec` und `codex/s05c-native-state-store`. Der letzte bekannte Store-Sign-off ist nur für den Testadapter. Owner-/Ancestor-Reparse-/Symlink-Fixtures sind weiterhin BLOCKED; Namespace-Dauerhaftigkeit und Crash-Atomicity NOT_RUN; kein qualifiziertes `SUCCESS`. Diese Zweige sind kein Beleg für Provider-Cutover.
- OD-01, kanonischer Stage 0/G2, kanonischer G4, Referenz G3/G4 und Produktionsverteilung behalten ihre dokumentierten Gate-Zustände. Minecraft-Start, primäre Instanz, CT 600 und Funnel bleiben tabu.

## Worktrees und Schutz vor Datenverlust

Am Snapshot waren 168 Worktrees vorhanden. Neben dem Root-Checkout waren folgende Worktrees dirty; uncommittete Änderungen oder Ignored/Untracked-Dateien erhalten und vor jeder Nutzung mit `git status` prüfen:

- `feature-INT-09a-slice`
- `feature-PRV-01-02-provision`
- `feature-SVC-01-03-service`
- `feature-UX-01-02-startup`
- `fix-S02-idle-wakeup`
- `integration-trial-s05-s08` (nur untracked Python-Cache beim Snapshot)
- `s02-device-removal`
- `s06-mot004-measure`
- `s09-native-composed-parity`
- `s09-native-state-qual` (untracked `out-native-state/`)
- `s09-s12-independent-review`
- `s09a-701-contract`
- Root checkout: diese Prompt-Datei

Das ist kein vollständiges Arbeitsinventar; erneut live erfassen. Keine Worktrees oder Branches bereinigen, zurücksetzen, löschen, umschreiben oder verschieben. WIP-Branches als Referenz lesen, nicht blind mergen oder doppelt implementieren. Es liefen Codex-Prozesse; das bestätigt weder eine aktive Implementierung noch deren Leerlauf. Vor dem Start weitere Prozesse/Agenten/Loops, aktuelle Aufgaben, Modelle und Quoten prüfen. Keine alten Loop-/Chain-Skripte starten.

## Erste Schritte im neuen Orchestrator-Chat

1. `AGENTS.md`, `PLAN.md`, Architektur, `OPEN_DECISIONS.md`, `SESSION_INDEX.md`, Git-Workflow, Release-Workflow und Teststrategie lesen. `docs/OWNER_DECISIONS.md` lesen, falls es auf dem aktuellen Owner-Branch liegt; andernfalls die bindenden Owner-Beschlüsse in README und Campaign prüfen. Danach `docs/BLOCKER_CAMPAIGN.md` auf dem aktuellen Kandidaten sowie die neuesten relevanten S00/S05/S06/S07/S09/S12-Handoffs lesen. Behandle Berichte als Behauptungen und prüfe sie gegen Git, CI und vorhandene Evidenz.
2. Live prüfen: `main`/`origin/main`, Kandidatenbranch und Remote, exakte Commit-Ancestry, alle dirty Worktrees, laufende Agenten/Prozesse, jüngste Campaign-Änderungen und CI für den exakten Candidate-SHA. Keine veralteten Snapshot-Werte als aktuelle Tatsachen ausgeben.
3. Dem Owner kurz berichten: exakte Ausgangs-SHAs, Candidate-CI, bestätigte Fortschritte, offene/blockierte Arbeit, gefährdete dirty Worktrees und genau ein bis zwei sinnvolle nächste Pakete innerhalb der Owner-Prioritäten. Bereits entschiedene Punkte nicht erneut zur Freigabe vorlegen.
4. Vor Zuteilung ein Paket klein schneiden: ein Befund oder eine klar abgegrenzte Messung, Reproduktion, erlaubte Pfade, Gegenbeweis/Regression und exakte Abnahme. Unabhängige Pakete nur dann parallel vergeben, wenn Pfade und Verträge nicht überlappen.
5. Für jede Änderung: genehmigten Start-SHA und Owner-Identität prüfen; kurzlebigen Branch im separaten Worktree; pinned Tools verwenden; gezielte Tests; volle Diff-/Secret-/Provenienzprüfung; exakte Evidenz und Handoff. Keine planfremde Fortschreibung durch Implementierer. Push nur des zugewiesenen Branches nach Identitäts- und Inhaltsprüfung; PR oder dokumentierte Integration statt Merge nach `main`.

## Harte Grenzen

- Kanonische Anforderungen aus ADR-007 bleiben exakt bestehen. Der Beta-Risikobeschluss ist eng begrenzt und ändert weder technische Gate-Ergebnisse noch Produktionsfreigabe.
- Keine Injection, Debugger-Exposition, beliebige Remote-Ausführung, Concealment, Capture-Unterdrückung, impliziter Startup-Ersatz, unfreigegebene Game-Hooks, Minecraft-Start oder Änderung an primärer Installation/Welt.
- Keine Änderung an Referenz-Repositories, CT 600, Funnel oder Produktion. Keine Secrets aus `.env`, Umgebungsvariablen oder Credential-Stores ausgeben oder an Agenten geben.
- Helper-CFG/CET, Trust-State, signierte Inventory-Voraussetzungen und übrige Gates nicht umgehen. Nativer Verifier bleibt test-only, bis Parität, Provider-/Store-Qualifikation, exact-package Gates und unabhängige Review belegt und ein gesonderter Cutover freigegeben sind.
- Bereits erteilte Owner-Freigabe für native QA: `%LOCALAPPDATA%\Motchi\qa\trust-state\<environment>`, lokales NTFS, keine Netzwerk-/Wechsel-/Roaming-Laufwerke oder Reparse-Links, ACL nur aktueller Benutzer und SYSTEM ohne Vererbung, QA-Kopien teilen den Store mit OS-Lock; einmalige explizite Enrollment aus disposable Test-Root, danach fehlender Zustand fail-closed. Keine Aussage zu Produktionszustand, Go-State-Import oder Administrator-/Disk-Rollback-Schutz.
- Gates klassifizieren exakt als PASS, FAIL, BLOCKED oder NOT_RUN. Keine S13/S14- oder Produktionsfreigabe aus lokalen Standalone-Ergebnissen ableiten.

## Übergabe

Am Ende den exakten Candidate-/Branch-SHA, Änderungen, Quellen und Lizenzen, Befehle, Evidenzpfade und Digests, Scope und Gate-Klassifikation, Reviewer/CI-Status, Defekte, offene Entscheidungen, Rollback und nächsten Schritt dokumentieren. Keine Secrets oder unnötigen absoluten Maschinenpfade in Commits oder Handoffs. Vor Push Autor, Committer und Commit-Nachricht des gesamten Outgoing-Ranges prüfen; nur Owner-Identität, keine KI-Co-Author- oder Attribution-Trailer. Keine History-Rewrites, Force-Pushes, Main-Merges, Veröffentlichung oder Bereinigung ohne explizite Autorisierung.
