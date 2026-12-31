package shake.core

/**
 * Leads through the tests: says what to do, watches the car's state, counts only the seconds that qualify, and
 * says what is missing. Knows nothing of a screen or a voice; the app hands it the time and the values.
 */
class GuidedRunner(private val cfg: Config, tests: List<TestDef>, private val place: String, private val out: Out) {
    interface Out { fun say(text: T2); fun segment(s: Segment) }
    enum class Phase { WAIT, SETTLE, MEASURE, PAUSED, DONE }

    /** One test's own progress. Driving tests run side by side: whatever qualifies counts, whenever it happens. */
    inner class Run(val test: TestDef) {
        var step = 0; internal set
        var round = 1; internal set
        var counted = 0.0; internal set
        var phase = Phase.WAIT; internal set
        internal var since = 0L
        internal var openAt = 0L
        internal var last = 0L
        val now get() = test.steps[step]
        val done get() = phase == Phase.DONE
        val left get() = if (done) 0.0 else (now.seconds - counted).coerceAtLeast(0.0)
        /** 0 to 1 over all of the test. */
        val part: Double get() { val one = test.steps.sumOf { it.seconds }; return if (done) 1.0 else ((round - 1) * one + test.steps.take(step).sumOf { it.seconds } + counted) / (one * test.repeat) }
        var missing: List<T2> = emptyList(); internal set

        internal fun tick(now: Long, value: (String) -> Double, box: Boolean, manual: Boolean, paused: Boolean) {
            if (done) return
            val s = this.now
            val known = s.conds.filter { !value(it.signal).isNaN() }
            missing = when {
                paused -> listOf(T2("paused", "מושהה"))
                !box -> if (manual) emptyList() else listOf(T2("press Start when it is so", "לחץ התחל כשזה כך"))
                known.size < s.conds.size -> listOf(T2("waiting for the car's data", "ממתין לנתוני הרכב"))
                else -> s.conds.filter { !it.holds(value(it.signal)) }.map { it.fix ?: T2("${it.signal} ${it.op} ${it.value}", "${it.signal} ${it.op} ${it.value}") }
            }
            val ok = missing.isEmpty()
            when (phase) {
                Phase.WAIT, Phase.PAUSED -> if (ok) { phase = Phase.SETTLE; since = now }
                Phase.SETTLE -> if (!ok) phase = Phase.WAIT else if (now - since >= test.settle * 1e9) { phase = Phase.MEASURE; openAt = now; last = now }
                Phase.MEASURE -> {
                    // An event's time runs out by itself: the revs of a blip break any condition on them.
                    if (s.kind == "event" && !paused || ok) {
                        counted += (now - last) / 1e9
                        last = now
                        if (counted >= s.seconds) { close(now); forward() }
                    } else { close(last); phase = Phase.PAUSED }
                }
                Phase.DONE -> {}
            }
        }
        internal fun close(at: Long) { if (openAt > 0 && at - openAt > 400_000_000) out.segment(Segment(test.id, now.label, test.place.ifEmpty { place }, openAt, at, round)); openAt = 0 }
        internal fun forward() {
            counted = 0.0
            phase = Phase.WAIT
            if (++step >= test.steps.size) { step = 0; if (++round > test.repeat) { round = test.repeat; step = test.steps.size - 1; phase = Phase.DONE } }
        }
    }

    val runs = tests.map { Run(it) }
    private val side = tests.isNotEmpty() && tests.all { it.steps.size == 1 && it.steps[0].kind == "hold" && it.group != "parked" }
    var at = 0; private set
    var paused = false; private set
    /** Without the box: the driver says when it is so. */
    var manual = false; private set
    private var told = ""
    private var quietUntil = 0L
    val current: Run? get() = if (side) runs.firstOrNull { it.phase == Phase.MEASURE } ?: runs.getOrNull(at)?.takeIf { !it.done } ?: runs.firstOrNull { !it.done } else runs.getOrNull(at)
    val finished get() = runs.all { it.done }
    /** While measuring, nobody speaks: the speaker shakes the phone. */
    val measuring get() = runs.any { it.phase == Phase.MEASURE || it.phase == Phase.SETTLE }

    fun tick(now: Long, value: (String) -> Double, box: Boolean, speaking: Boolean = false) {
        if (finished) return
        // The voice first, then the silence, then the seconds.
        if (speaking) quietUntil = now + 300_000_000
        val hush = now < quietUntil
        if (side) { for (r in runs) if (!hush || r.phase == Phase.MEASURE) r.tick(now, value, box, manual, paused) } else {
            val r = runs[at]
            val key = "$at ${r.step} ${r.round}"
            if (key != told) { told = key; if (!box) manual = false; announce(r); quietUntil = now + 500_000_000; return }
            if (!hush || r.phase == Phase.MEASURE) r.tick(now, value, box, manual, paused)
            if (r.done && at < runs.size - 1) at++
        }
        if (finished) out.say(T2("All done", "הכול הסתיים"))
        else if (side) current?.let { r -> val key = "${r.test.id} ${r.round}"; if (key != told && !measuring) { told = key; announce(r) } }
    }
    private fun announce(r: Run) = out.say(if (r.step == 0 && r.round == 1 && r.test.steps.size > 1) T2("${r.test.name.en}. ${r.now.say.en}", "${r.test.name.he}. ${r.now.say.he}") else r.now.say)

    fun go() { manual = true; paused = false }
    fun pause(now: Long) { if (paused) paused = false else { paused = true; for (r in runs) if (r.phase == Phase.MEASURE) { r.close(now); r.phase = Phase.PAUSED } } }
    fun skip(now: Long) { val r = current ?: return; if (r.phase == Phase.MEASURE) r.close(now); r.forward(); manual = false; if (side) { r.phase = if (r.done) Phase.DONE else Phase.WAIT }; if (!side && r.done && at < runs.size - 1) at++ }
    fun again(now: Long) { val r = current ?: return; if (r.phase == Phase.MEASURE) r.close(now); r.counted = 0.0; r.phase = Phase.WAIT; manual = false; told = "" }
    fun stop(now: Long) { for (r in runs) { if (r.phase == Phase.MEASURE) r.close(now); r.phase = Phase.DONE } }
}
