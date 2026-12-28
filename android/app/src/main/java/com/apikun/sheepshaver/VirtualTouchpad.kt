/*
 * SheepShaver for Android - virtual touchpad
 *
 * Turns the emulator surface into a relative touchpad (like a laptop
 * trackpad): the Mac pointer moves by the finger's motion deltas, it does
 * not jump to the finger. This is also the mode programs that grab the
 * mouse (games, 3D renderers like Bryce) need: they read relative motion
 * and re-center the cursor themselves.
 *   glide one finger          -> move the mouse pointer (scaled 1:1)
 *   tap                       -> left click (two quick taps = double click)
 *   press & hold, then glide  -> drag with the left button held
 *   two-finger tap            -> right click
 *   two-finger glide          -> scroll wheel
 *   three-finger tap          -> middle click
 */
package com.apikun.sheepshaver

import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs

class VirtualTouchpad(private val view: View, private val sink: Sink) {

    interface Sink {
        /** Pointer movement since the last event, in view pixels. */
        fun pointerMove(dx: Int, dy: Int)

        /** button: 0 = left, 1 = right, 2 = middle. */
        fun button(button: Int, down: Boolean)

        /** Mouse wheel: +1 scrolls up, -1 scrolls down. */
        fun wheel(dy: Int)
    }

    private companion object {
        const val TAP_TIMEOUT = 220L         // ms: max press duration of a tap
        const val MULTI_TAP_TIMEOUT = 300L   // ms: max duration of a 2/3-finger tap
        const val LONGPRESS_TIMEOUT = 400L   // ms: hold before the drag engages
        const val TAP_SLOP_DP = 16f          // dp: movement that spoils a tap
        const val SCROLL_SLOP_DP = 12f       // dp: glide distance before scrolling
        const val SCROLL_STEP_DP = 32f       // dp: glide distance per wheel notch
    }

    private enum class Mode { IDLE, ONE, MULTI }

    private val density = view.resources.displayMetrics.density
    private val tapSlop = TAP_SLOP_DP * density
    private val scrollSlop = SCROLL_SLOP_DP * density
    private val scrollStep = SCROLL_STEP_DP * density

    private val handler = Handler(Looper.getMainLooper())

    private var mode = Mode.IDLE

    // Single-finger tracking.
    private var trackId = -1
    private var lastX = 0f
    private var lastY = 0f
    private var downX = 0f
    private var downY = 0f
    private var tapCandidate = false
    private var dragEngaged = false
    private val longPress = Runnable { engageDrag() }

    // Multi-finger tracking.
    private var multiDownTime = 0L
    private var scrollAnchorY = 0f
    private var scrollAccum = 0f
    private var scrollEngaged = false
    private var multiClickSent = false

    private fun engageDrag() {
        if (mode == Mode.ONE && !dragEngaged) {
            dragEngaged = true
            sink.button(0, true)
        }
    }

    /** Forward a glide delta to the Mac as a relative pointer movement. */
    private fun movePointer(dx: Float, dy: Float) {
        sink.pointerMove(dx.toInt(), dy.toInt())
    }

    /** Release everything and return to the idle state. */
    private fun endGesture() {
        handler.removeCallbacks(longPress)
        if (dragEngaged) {
            dragEngaged = false
            sink.button(0, false)
        }
        mode = Mode.IDLE
        trackId = -1
    }

    fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                endGesture()  // defensive: never leak a held button
                mode = Mode.ONE
                trackId = event.getPointerId(0)
                lastX = event.x
                lastY = event.y
                downX = lastX
                downY = lastY
                tapCandidate = true
                dragEngaged = false
                multiClickSent = false
                scrollEngaged = false
                // In relative mode the Mac owns the pointer position, so
                // there is nothing to re-sync on touch-down; a tap-click
                // lands wherever the Mac cursor currently is.
                handler.postDelayed(longPress, LONGPRESS_TIMEOUT)
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                handler.removeCallbacks(longPress)
                tapCandidate = false
                if (dragEngaged) {  // a second finger cancels an ongoing drag
                    dragEngaged = false
                    sink.button(0, false)
                }
                mode = Mode.MULTI
                multiDownTime = System.currentTimeMillis()
                scrollAnchorY = averageY(event)
                scrollAccum = 0f
                scrollEngaged = false
            }

            MotionEvent.ACTION_MOVE -> when (mode) {
                Mode.ONE -> {
                    val i = event.findPointerIndex(trackId)
                    if (i >= 0) {
                        val x = event.getX(i)
                        val y = event.getY(i)
                        if (tapCandidate &&
                            (abs(x - downX) > tapSlop || abs(y - downY) > tapSlop)
                        ) {
                            tapCandidate = false
                            handler.removeCallbacks(longPress)
                        }
                        movePointer(x - lastX, y - lastY)
                        lastX = x
                        lastY = y
                    }
                }

                Mode.MULTI -> {
                    val y = averageY(event)
                    val dy = y - scrollAnchorY
                    if (scrollEngaged || abs(dy) > scrollSlop) {
                        scrollEngaged = true
                        scrollAnchorY = y
                        scrollAccum += dy
                        // Touch-screen feel: glide up to reveal content below
                        // (scroll down), glide down to scroll up.
                        while (scrollAccum >= scrollStep) {
                            sink.wheel(1)
                            scrollAccum -= scrollStep
                        }
                        while (scrollAccum <= -scrollStep) {
                            sink.wheel(-1)
                            scrollAccum += scrollStep
                        }
                    }
                }

                Mode.IDLE -> {}
            }

            MotionEvent.ACTION_POINTER_UP -> {
                if (mode == Mode.MULTI) {
                    val remaining = event.pointerCount - 1
                    if (remaining >= 1) {
                        // Short multi-finger press without scrolling = click.
                        if (!scrollEngaged && !multiClickSent &&
                            System.currentTimeMillis() - multiDownTime <= MULTI_TAP_TIMEOUT
                        ) {
                            multiClickSent = true
                            val b = if (event.pointerCount == 2) 1 else 2
                            sink.button(b, true)
                            sink.button(b, false)
                        }
                        if (remaining == 1) {
                            // The surviving finger becomes the tracking finger.
                            reanchor(event)
                            mode = Mode.ONE
                            scrollEngaged = false
                        }
                    }
                }
            }

            MotionEvent.ACTION_UP -> {
                if (mode == Mode.ONE) {
                    handler.removeCallbacks(longPress)
                    if (dragEngaged) {
                        sink.button(0, false)
                        dragEngaged = false
                    } else if (tapCandidate &&
                        event.eventTime - event.downTime <= TAP_TIMEOUT
                    ) {
                        sink.button(0, true)
                        sink.button(0, false)
                    }
                }
                mode = Mode.IDLE
                trackId = -1
            }

            MotionEvent.ACTION_CANCEL -> endGesture()
        }
        return true
    }

    /** Point the tracker at the finger that was not just lifted. */
    private fun reanchor(event: MotionEvent) {
        val lifted = event.getPointerId(event.actionIndex)
        for (i in 0 until event.pointerCount) {
            val id = event.getPointerId(i)
            if (id != lifted) {
                trackId = id
                lastX = event.getX(i)
                lastY = event.getY(i)
                downX = lastX
                downY = lastY
                tapCandidate = false
                return
            }
        }
    }

    private fun averageY(event: MotionEvent): Float {
        var sum = 0f
        for (i in 0 until event.pointerCount) sum += event.getY(i)
        return sum / event.pointerCount
    }
}
