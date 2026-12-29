# Recognizing a crossing

A fixed S-57 BRIDGE must have a single fixed category (CATBRG 1), one
resolved VERCLR, metric width HORCLR and no unresolved operations or non-edge
relationships. The line must have just two vertices and the stated width must
cover the entire line. Both ends must be outside the swept hull. This rejects
a long deck with an unlocated opening. Multiple individually encoded spans
are checked separately. Piers remain independent exclusions.

## NOAA bridge decks

NOAA draws a bridge as polygons of the whole deck, often one per span. A deck
qualifies with fixed categories only (1 fixed, 10 viaduct, 11 aqueduct,
12 suspension, optionally with 9 footbridge), one resolved VERCLR and no
status, condition or dates. The opening is located on the deck:

* If HORCLR is at least 80% of the length, it is the middle of the deck. If it
  exceeds the length, the whole deck is open.
* A charted fairway under the deck is open as well.
* The rest of the deck is closed like a pier.

The height is the lowest of VERCLR and every height in the note. A note that a
traveler or platform reduces the clearance lowers it by the stated figure, in
addition to any other height in the note. Metres and feet are read. Without a
figure the bridge stays unresolved. So do bridges under construction,
closed, damaged or with a reported or approximate clearance. Every note also
appears as an advisory.

An overhead cable of NOAA often has only the height of the wire (VERCLR) and no
safe clearance. Its height then has to exceed the air draft and the overhead
margins by another 10 m, against arcing. The candidate carries an advisory.
**Check the required distance with the operator of the line.**

## Other crossings

Other eligible cases include individually located SpanFixed, SpanOpening
with matching operational confirmation and cables with safe vertical
clearance. Water-level corrections use the clearance reference. A local
sounding reference cannot establish a bridge elevation. Gates, pipes
without a verified clearance and ambiguous aggregate decks remain unresolved.
