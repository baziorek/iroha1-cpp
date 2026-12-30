# Iroha Governance — notatki do wysłania (TODO)

Status: **odłożone** — na Telegramie Irohy coś się dzieje, na Discordzie
nie bardzo; podejrzenie że synchronizacja kanałów leży. Napisać tam.

## Kontekst (stan na 2026-12-07, zweryfikowane)

- Raporty projektowe przeniosły się z `hyperledger/toc` do
  `LF-Decentralized-Trust/governance`, katalog `tac/project-updates/`.
- Cadencja 2026: **annual review (H1)** + **mid-year update (H2)**.
- Harmonogram Irohy 2026 (`tac/project-updates/2026/2026-schedule.md`):
  - annual: 2026-02-12 → złożony jako PR #310, merged 2026-04-23
    (`2026-annual-Hyperledger-Iroha.md`)
  - mid-year: **2026-08-20**
- Mid-year **został złożony**: PR
  https://github.com/LF-Decentralized-Trust/governance/pull/356
  (autor `takemiyamakoto`, 2026-08-13). Approvaly: matthew1001 (20.08),
  VRamakrishna (22.10). Dyskusja merytoryczna w komentarzach
  (mbrandenburger: linki do Iroha 3 releases, migracja 2→3, LFDT
  mentorship, pytanie o spadek liczby organizacji/kontrybutorów).
- **Problem**: TAC zawołał binding vote 2026-11-13 (`/vote-tacProjectUpdate`
  od `ryjones`). Głosowanie zamknęło się 2026-11-27 jako **FAILED**:
  0 za, 0 przeciw, **11 not voted** — zerowa frekwencja TAC, nie
  odrzucenie treści. PR nadal OPEN, raport nie jest w
  `tac/project-updates/2026/`.
- Reguła: brak zgłoszenia w ciągu 2 miesięcy od terminu → ryzyko
  **Dormant state**. Termin minął ~20.10.2026.
- Uwagi: my (Grzegorz Bazior) jesteśmy wymienieni z imienia w raporcie
  2022 Q4 jako aktywny kontrybutor Irohy 1. Raporty są per-projekt
  „Hyperledger Iroha" (umbrella Iroha 2 + Iroha 3/SORA Nexus);
  Iroha 1-CPP w rocznym raporcie nie jest wspominana.

## Kluczowe linki

- PR z mid-year reportem (OPEN, vote failed):
  https://github.com/LF-Decentralized-Trust/governance/pull/356
- Harmonogram 2026:
  https://github.com/LF-Decentralized-Trust/governance/blob/main/tac/project-updates/2026/2026-schedule.md
- Zasady raportowania (Dormant rule):
  https://github.com/LF-Decentralized-Trust/governance/blob/main/tac/governing-documents/project-updates.md
- Instrukcja mid-year update:
  https://github.com/LF-Decentralized-Trust/governance/blob/main/tac/project-updates/mid-year-update-instructions.md
- Nasz PR z reanimacją Irohy 1 (do „footnote" w raporcie):
  https://github.com/baziorek/iroha1-cpp/pull/5693
- Repo forka: https://github.com/baziorek/iroha1-cpp (branch
  `iroha1-main`, tag `1.6.1`)

## Szkic wiadomości (EN) do wklejenia

```
Hey team 👋 Governance heads-up for the Iroha project:

Your 2026 mid-year report is filed as PR
https://github.com/LF-Decentralized-Trust/governance/pull/356 —
thanks for doing that on time! However, the TAC binding vote
(/vote-tacProjectUpdate, closed 27.11) failed with 0 votes cast:
0 in favor, 0 against, 11 not voted. So the report is still open
and hasn't been merged into tac/project-updates/2026/.

Under the TAC rules, updates must land within two months of the
scheduled due date (2026-08-20) or the project risks moving to
Dormant status:
https://github.com/LF-Decentralized-Trust/governance/blob/main/tac/governing-documents/project-updates.md

Probably worth pinging ryjones / the TAC channel to re-run the vote
or sort out the process. Happy to help draft anything if useful!

And since you're celebrating 10 years of Iroha — if the
"current plans / project health" section needs a footnote, I've been
reanimating Iroha 1 (the C++ codebase) on my fork: modern toolchain,
evmone replacing the unmaintained Burrow Go dependency, and a
non-interactive CLI mode. PR ready for review:
https://github.com/baziorek/iroha1-cpp/pull/5693
```

## Otwarte pytania / do sprawdzenia przy wysyłce

- [ ] Czy vote na PR #356 da się zawołać ponownie (kto może
      `/vote-tacProjectUpdate` — pewnie członek TAC, np. ryjones)?
- [ ] Czy jest publiczny kanał TAC/gov-discuss gdzie da się popchnąć
      re-vote?
- [ ] Czy Project Update trzeba zgłaszać jako issue gdzieś, żeby TAC
      zauważył?
- [ ] Zaktualizować szkic jeśli do tego czasu coś się zmieni
      (np. PR #356 zostanie merged/closed).
