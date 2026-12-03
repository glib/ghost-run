# 0011 — The AI edit: Claude picks the first cut, Liam revises, Resolve finishes

Status: accepted (2026-12-03). Nothing is built yet. Work is tracked in the
"AI edit" milestone (#131–#137). The app side waits for the C++ rewrite
(0010); the first step is a script that doesn't.

## Context

0004 planned a first edit made by Ghost Run: stingers, the intro animation,
a talking intro, the runs, a wrap-up, with every section suggested from the
clips' audio and motion and then accepted or nudged by Liam. 0005 turned
that into video kinds. The audio suggestions (0004 step 2) were never built.

Liam's experience is that Claude, looking at the footage itself, picks the
right action far better than loudness spikes and motion can: it can tell a
drop or a near-miss from wind noise and a rough patch of trail, and it
understands what a kind and a goal are asking for. Max now includes $100 a
month of API credits, which covers this many times over at 4–8 videos a
month.

Liam's answers (2026-12-03):

- **Liam (or Claude) picks the clips**, imports them, selects them in the
  Library and starts an **AI edit from selected**, with a kind and a goal.
- Claude makes the edit; Liam watches it **in Ghost Run**, says what he does
  and doesn't like, and Claude revises until it's right. Picture ungraded
  and audio untreated until then.
- The approved edit goes to Resolve as **separate clip slices** at the same
  source in and out points, staged on the timeline, so Liam grades each
  clip, uses colour groups, mixes and renders there.
- Each new project is **set up the same way**: his standard node tree, his
  audio setup, colour groups. These are templates he expects to change the
  first few times, not something done by hand per video.
- The grade keeps shadows a little lifted and flat rather than crushed, so
  they hold detail and don't turn into noise and compression blocks.
- After the render, **ffmpeg measures** it and Claude says what to tweak.
- **4–8 videos a month.**

## Decision

### Paying for it

- The **Claude API**, paid from the Max plan's monthly API credits, linked to
  a Console organization for Ghost Run (#131). The credits don't cover Claude
  Code, so Ghost Run calls the API directly rather than running `claude -p`.
- **No auto-reload and no bought credits:** if a month's credits run out,
  requests stop until the next month. Nothing is ever charged beyond them.
- Each request's cost (from `usage`) is kept with the video and shown.
- Expected cost: a few dollars per video for the first edit, cents per
  revision.

### What Claude sees

The API takes images and text, not video files. For the selected clips only:

- **Frame sheets** from the proxies: 2 frames a second by default, tiled with
  each frame's clip and timecode burned in. A clip can be sampled more
  densely when it carries the video.
- **A transcript** of the talking, from whisper.cpp, run locally.
- **The run's markers** (Start, sectors, Finish) and times, and **Strava's
  speed** per second where the clip is matched (0005).
- **The kind** (its sections, in order) and **Liam's goal**, in a sentence.
- Nothing else from the catalog. The frames and transcript do leave the
  machine, to Anthropic; nothing is sent for footage that wasn't selected.

### The edit list

- Claude returns an **edit list** as structured output: the kind, then items
  in order, each with the clip, source in and out, its section (stinger,
  intro, run, wrap-up, …), and a one-line reason.
- Ghost Run **checks every list**: in and out inside the clip, sections in
  the kind's order, lengths within the kind's bounds (0004's stinger rules
  are the defaults). A list that fails is sent back once with the errors.
- Model: **Claude Opus 5.5**, with refusal fallbacks on. A cheaper first pass
  (e.g. Claude Haiku 5.5 tagging the frames) only if #132 shows the cost
  needs it.
- Lists are kept in the app's library database, **every revision** with the
  feedback that produced it. `timer_db.yaml` is unchanged.

### Review and revisions

- Ghost Run renders a **540-line preview** of the list from the proxies
  (ffmpeg, ungraded, the clips' own audio) and plays it, each item showing
  its section and reason.
- Feedback is **per item** (keep, drop, swap, trim, comment), **at a
  timestamp**, and **overall**. It goes to Claude with the current list, in
  the same conversation; the answer is the next version.
- Any version can be viewed and restored. **Approve** picks the one that goes
  to Resolve.

### Into Resolve

- From the approved list, Send to Resolve makes the project as 0004 does: a
  timeline file the bridge imports, 0004's tracks (V1 footage, V2 intro
  animation and timer overlays, A1 clip audio), intro animation and joins.
  Each item is its own slice of the source clip.
- **Standard setup, from templates** kept with the brand kit, outside the
  repo, paths in Settings:
  - the project starts from a **template project** holding the Fairlight
    setup (track effects, buses, loudness target);
  - Liam's **standard node tree** (a saved grade) is applied to each clip;
  - **one colour group per source clip**, so every slice of a clip shares a
    grade.
  - What Resolve's scripting can and can't do here is checked in real
    Resolve first (#133), as 0004's timeline file was; anything it can't do
    gets a manual fallback.
- Liam grades, mixes, reviews and saves; the render uses 0009's presets, so
  export settings stay the same video to video.

### Checking the render

- **ffmpeg measures** the render: loudness (integrated, range, true peak)
  against YouTube's −14 LUFS and −1 dBTP; the noise floor in quiet parts;
  video levels (clipping at either end, crushed shadows); shadow noise;
  compression blocking and blur.
- **Claude reads the numbers** and frames from the worst moments and writes
  what to tweak, at timeline timecodes. When the same issue keeps coming up,
  it says which template to change instead.
- Measurements are kept per video, so trends show across videos.

### Relation to 0004

- 0004's structure, tracks, intro animation, joins, timeline file and
  thumbnails stand.
- Claude's picks **replace 0004's audio-based suggestions** for sections.
  Those stay unbuilt; they come back only if #132 shows Claude's picks
  aren't good enough.

## Order of work

1. #131 (Liam): link the credits, make a key.
2. #132: `scripts/ai_edit_check.py` runs the whole loop (frames, transcript,
   edit list, revisions, preview) on 2–3 past videos and compares Claude's
   picks with the edits Liam actually made. Liam decides whether to go on.
3. #133: the template project, grade and colour groups in real Resolve.
4. #134: AI edit from selected in the C++ app (after the Library, #111).
5. #135: the review screen (with or after Videos, #115).
6. #136: Send to Resolve with the standard setup.
7. #137: checking the render.

## Consequences

- The edit depends on Claude's judgement, so the review step is the core of
  the design, as 0004 said of its suggestions.
- Footage frames and transcripts go to Anthropic's API. Only the selected
  clips, only for this.
- A month without credits left means no AI edits until the next one; the
  rest of Ghost Run is unaffected.
- The templates are Liam's to change; a better grade or audio chain is an
  edit to a file, not to Ghost Run.
