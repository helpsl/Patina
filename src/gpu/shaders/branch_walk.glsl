// How far a branch gets. Over branch_path.glsl and Taken: how early another was at a texel (0: none).
// How many of its steps there are before it comes to where another was before it, or leaves its face. The first few are
// let be: they are on what it leaves.
int StepsTaken(Branch k) {
    int i = 0;
    for (; k.steps > 0 && i <= k.steps; ++i) {
        const int at = BranchTexel(k, i);
        if (at < 0 || (i > 10 && Taken(uint(at)) > EarlyAt(k, i) + Div(3.0f, k.whole)))
            break;
    }
    return i;
}
