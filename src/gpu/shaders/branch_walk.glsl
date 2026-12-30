// How far a branch gets. Over branch_path.glsl and Taken: how early another was at a texel (0: none).
// How many steps a branch takes before it meets one that was there earlier, or leaves its face. Its first few always
// count: they still lie on the branch it forks from.
int StepsTaken(Branch k) {
    int i = 0;
    for (; k.steps > 0 && i <= k.steps; ++i) {
        const int at = BranchTexel(k, i);
        if (at < 0 || (i > 10 && Taken(uint(at)) > EarlyAt(k, i) + Div(3.0f, k.whole)))
            break;
    }
    return i;
}
