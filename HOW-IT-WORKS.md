# The gdART sauce

How Pixel Importer Plus turns images, GIFs and videos into Geometry Dash objects without eating your whole object limit.

**The big idea:** don't place pixels. Paint overlapping rectangles, like layers of paper, and hide the mess underneath.

| Real result (default detail) | Merging pixels row by row | This mod |
|---|---|---|
| gdART logo, 248×256 | 10,266 objects | **1,417** |
| 30-frame dance GIF, 120×144 | 32,633 objects | **5,447**, triggers included |

## The secrets

### 1. Layers hide the work
A black outline around a yellow face doesn't need to be an outline. It can be a big black block with yellow on top. Every color may run underneath the colors above it, so awkward shapes become a few big rectangles.

### 2. The color order is searched for
Which color goes at the bottom changes the object count a lot. The mod starts with the most common color at the bottom, then keeps swapping and moving colors, recounts the rectangles, and keeps whatever is cheaper. Small patches of a color can also move to a higher layer if that saves objects.

### 3. Tight corners go first
The pixels with the least room around them have the fewest options, so they pick their rectangle first. Each one takes the rectangle that covers the most uncovered pixels. Then a cleanup pass throws out any rectangle that later ones made pointless.

### 4. It sees color roughly like you do
Colors are compared in OKLab, where equal distances look about equally different. When shrinking, pixels vote for a color instead of being averaged, so edges stay crisp and don't turn muddy.

### 5. It drops what you wouldn't notice
Ragged edges between similar shades get cleaned up. Rectangles that barely change the picture are deleted, but never if that would leave a hole. High-contrast lines and spots stay.

### 6. Auto mode actually tries things
It isn't a preset. Auto builds up to about 50 quick versions with different sizes, color counts and cleanup levels, compares each with the original, and picks the best trade between looks and objects. The Detail slider sets how many objects a better likeness is worth.

### 7. Slopes are turned squares
With only upright squares, every slope is a staircase, and every step costs an object. For normal images, the mod can turn squares by 45 degrees, so one object replaces the whole staircase and the edge comes out straight. A 120 pixel cube icon went from 466 objects to 158 on Very low. Real pixel art keeps its steps, and GIFs and videos only use upright squares.

### 8. Low levels ignore the blur
Edges in images are slightly blurred, which adds in-between shades nobody asked for. Below Medium, still images snap those shades to the real color next to them.

They also check that no whole shade goes missing, such as the shadows on skin.

### 9. One color channel for everything
Every object is the same plain square on one pure red channel. Each gets its own hue, saturation and brightness shift, so a whole picture uses **one** channel.

That makes colors nearly free: only the extra pieces cost objects. High levels use up to 128 colors, as many as the picture needs.

### 10. Colors are real ones
Averaging similar pixels turns black outlines gray and white dull. Where most of a group is close to one color, the mod takes that color instead of the average. GIFs and videos pick their colors from up to 32 frames, so a color that only shows up for a moment still counts.

### 11. High levels are judged up close
Near Max, the mod compares its tries with a much larger copy of the original, so small text and thin lines count. Images can use up to 1024 pixels on the longest side, GIFs and videos up to 256.

## The GIF sauce

- **Objects live through time.** The mod doesn't rebuild every frame. It looks for rectangles that cover the most space *and* the most frames, so something that holds still is placed once.
- **Shared schedules.** Objects that appear and disappear together share a group, and nearly matching ones are nudged onto the same timing. Fewer groups, fewer triggers.
- **No flicker tax.** Tiny color noise between frames is smoothed away instead of costing objects.
- **Timing that doesn't drift.** Each frame is started at its own time from the beginning of the loop, not by the frame before it, so rounding errors don't pile up. Delays aim between two of the game's 240 checks per second, so they land on the same one every time.
- **Unsticking loops.** Some GIFs have the same frame twice in an otherwise steady motion, so they stall once per loop. Those copies are dropped. GIFs that also rest elsewhere keep all their pauses.
- **Background removal.** It finds the most common border color and measures how clean it is. On pure white, even a slightly off-white shirt stays. It clears what connects to the edge, then larger closed gaps, like between legs. Small spots such as eyes stay, and so do white letters in logos. Thin frames around the picture and tiny crumbs go too.
- **No white seams.** Edge pixels are a mix of the character and the old background. The mod works out how much of each is in there and keeps only the character's color.

## The video sauce

MP4 and WebM become an animation first, then get all the GIF tricks above.

- **Only the frames that matter.** Smooth video skips frames evenly (30 a second becomes 15, 60 becomes 20), but the length and speed stay the same.
- **Copies get merged.** Video compression changes every frame a tiny bit. The mod compares small tiles: if none of them really changed, the last frame just stays longer.
- **Own WebM decoder.** Many Windows PCs can't read WebM, so Google's libvpx is built in. See-through WebMs stay see-through. MP4 uses the decoder Windows already has.
- **Long videos.** Up to 300 frames are used. Past 20 seconds that means fewer frames a second, and only the first 60 seconds count.

## Little tricks that make it look right in game

- Squares overlap by a hair, so no thin lines show between them.
- The game draws one Z layer in one go and scrambles it past 16,384 objects. Pictures over 12,000 objects are spread over several Z layers, bottom to top.
- Very large rectangles are split, because the game stops drawing an object once its middle is too far off screen.
- Fade and enter effects are off, and nothing has collision.
- Later GIF frames go on their own editor layer, so you only see the first one while building.

## The whole thing in one line

Load → remove background → pick settings → reduce colors → clean up → find the best layer order → cover with rectangles → drop the invisible stuff → place.

## Honest limits

- Real camera footage, photos, gradients and noise cost far more objects than logos and characters.
- "Best" means the best it found in a few seconds, not a proven minimum.
- It only saves objects. It does nothing about Geometry Dash's level moderation.
