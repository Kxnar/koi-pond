# The extra `O`

The box was already empty in buffer A, so when A came round again the pond never told the compositor to erase the orange `O` left by buffer B. Comparing against the last frame shown cut [frames with stale pixels](../bench/results/frames-581a892-vs-622d19f.json) from **115 of 625 to zero** in the two-buffer simulation.

![Magnified pond frames. The boxed spot is empty in A, then orange in B. When A returns, the old compositor view keeps the orange character and the fixed one clears it.](stale-pixels.png)
