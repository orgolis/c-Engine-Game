# Licensing — rationale and open items

Companion to [`../LICENSE`](../LICENSE). The licence file is the legal document; this
is the reasoning behind it and the list of things still to settle.

---

## ⚠ This has not been reviewed by a lawyer

The licence was drafted to match a stated intent, not by a solicitor, and a royalty
obligation is a **contract term** — it only means anything if it is enforceable where
you live and where your users do. Before relying on it:

- **Have it reviewed.** A few hundred currency units of an IP lawyer's time is cheap
  against a clause that turns out unenforceable the first time it matters.
- **Settle the governing-law clause.** Section 12 currently says "the Licensor's place
  of residence", which is vague on purpose because the jurisdiction was not known when
  it was written. Name the country.
- **Decide the copyright holder.** It currently reads `orgolis <orgolis123@gmail.com>`,
  a handle and an email. A legal name, or a company once one exists, is stronger. The
  licence already allows assignment to a future entity (section 9(c)) precisely so this
  can be changed later without re-licensing.

Until reviewed, treat the terms as a clear statement of intent rather than a
battle-tested instrument.

---

## Why not an open-source licence

The requirement was: public use, credit to the original developer, and a share of
revenue from commercial games built with the engine.

**No OSI-approved licence can do the third one.** The Open Source Definition forbids
restricting commercial use or any field of endeavour, so a royalty is categorically
outside it. Calling this "open source" would be inaccurate, and the community reacts
badly to that specific inaccuracy.

What it *is*, is the **Unreal Engine model**: source-available, free to learn and
build with, royalty above a revenue threshold. That is a well-understood and
respected arrangement.

Alternatives considered and rejected:

| Option | Why not |
|---|---|
| MIT / Apache-2.0 | Cannot require a royalty at all |
| Business Source License 1.1 | Restricts production use for N years then converts to open source — no royalty mechanism, and eventual conversion gives up the revenue model |
| PolyForm Noncommercial | Bans commercial use outright rather than sharing in it — worse for adoption *and* for revenue |
| Dual licence (GPL + commercial) | Would work, but GPL for the free tier makes every game built with it GPL, which no game developer will accept |

## Why these specific numbers

- **3% above EUR 250,000 lifetime per product.** The shape mirrors Unreal's, which
  game developers already recognise, but both numbers are deliberately gentler:
  Unreal charges 5% above USD 1,000,000. A lower rate over a lower threshold trades
  headline revenue for a much larger band of projects that owe something at all.
- The threshold is **per product, lifetime, and permanent** — the first €250k is never
  clawed back. A hobbyist or a small commercial release owes nothing, ever, which
  keeps adoption unobstructed while the engine is unknown.
- **Euro, not dollars**, because the Licensor is in the euro area and a royalty
  denominated in a foreign currency makes the amount owed depend on the exchange rate
  on an unspecified day. The licence names the ECB reference rate and the day.
- **Gross revenue, not profit.** Profit is arguable and auditable only with access to
  someone's books; gross is a number a store dashboard shows.

Both numbers are adjustable — but note that **raising them later only binds new
versions.** Section 9(d) keeps every released version available under the licence it
shipped with, which is the honest arrangement and also the one that stops people
fearing a rug-pull.

## Why the "cannot resell the Engine" clause

Section 5(a) is the one restriction with teeth. Without it, someone can take the
engine, rename it, and sell it as their own — which is the only use that competes
directly rather than building on top. Shipping a *game* that embeds the engine is
explicitly fine; shipping *the engine* is not.

---

## Why contributors are called out explicitly

Section 10 exists because the obvious worry about a royalty-bearing licence is *"if I
contribute, am I signing something away?"* Left unanswered, that question costs
contributions. The answer is written into the licence rather than a CONTRIBUTING file:
a contributor keeps the copyright in their work and keeps every right the licence
grants anyone else, and the only thing granted back is permission to ship the
contribution as part of the Engine under present and future licence versions.

That last part is not incidental. Without it, relicensing the Engine later would
require tracing and getting agreement from every past contributor, which in practice
means it can never be done.

Note what section 10 does **not** say: contributing does not waive the royalty on a
contributor's own products. That would create an incentive to contribute trivially in
order to ship commercially free of charge.

## The licences of others

What the Engine contains keeps its own licence, and nearly all of these licences ask for
their text to be passed on. So:

- Every folder in `third_party/` has the licence of what is in it.
  (`glad` and `tinygltf` have none: the code in them was written for the Engine.
  `tinyusdz-parts` has nothing but licences, those of the code inside TinyUSDZ.)
- [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md) has a table of the components and
  the text of every one of these licences.
- That file and `LICENSE` are in every package of the Engine since 0.8.6, and in the folder
  `licenses` of every exported game: from the Windows editor since 0.8.54, from Linux since
  0.9.51. A game for Linux is one file, so `MyGame.run --licenses` prints them.
- `notices_check` (part of `gws test`) compares the texts with `third_party/` and looks
  whether everything that makes a package sends them along.

Something new in `third_party/`? Put its licence next to it, add a row to the table and run
`notices_check --write`.

## Open items

1. **Legal review** — see above.
2. **Governing law** — name the jurisdiction in section 12.
3. **Copyright holder** — legal name or entity in place of the handle.
4. **Attribution enforcement is honour-based** and that is fine, but the engine could
   make compliance the path of least resistance — a built-in "Made with
   GameWorldshaper" splash that a product gets for free unless it opts out.
