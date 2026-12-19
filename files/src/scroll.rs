// macOS-like scrolling for one axis: eased steps for notched mouse wheels, direct tracking with
// inertia for precision touchpads and free-spinning wheels, and a rubber band past the ends
// that springs back.
use std::time::Instant;

#[derive(Clone, Copy, PartialEq, Debug)]
enum Mode {
    Idle,
    /// notched wheel: glide towards `target`
    Ease,
    /// precision input: follows the fingers, `raw` is the position without resistance
    Track,
    /// finger lifted with speed: coast and slow down
    Fling,
    /// past an end: spring back to the nearest bound
    Spring,
}

pub struct Scroller {
    pub pos: f32,
    target: f32,
    raw: f32,
    vel: f32,
    mode: Mode,
    last_input: Instant,
    last_tick: Instant,
    /// time of the last movement (overlay scroll bars show for a moment afterwards)
    pub last_move: Instant,
}

/// Distance a rubber band shows for an overscroll of `x` (Apple's formula); `d` = view size.
fn rubber(x: f32, d: f32) -> f32 {
    let d = d.max(1.0);
    (1.0 - 1.0 / (x * 0.55 / d + 1.0)) * d
}

fn rubber_inv(y: f32, d: f32) -> f32 {
    let d = d.max(1.0);
    let y = y.min(d * 0.95);
    y / (d - y) * d / 0.55
}

const TRACK_END_MS: u128 = 70;
const FLING_MIN: f32 = 250.0; // px/s
const SPRING_K: f32 = 170.0;
const SPRING_C: f32 = 26.0; // 2 * sqrt(K): critically damped

impl Default for Scroller {
    fn default() -> Self {
        let now = Instant::now();
        Scroller { pos: 0.0, target: 0.0, raw: 0.0, vel: 0.0, mode: Mode::Idle, last_input: now, last_tick: now, last_move: now - std::time::Duration::from_secs(10) }
    }
}

impl Scroller {
    /// Jumps to a position (no animation).
    pub fn set(&mut self, v: f32) {
        self.pos = v;
        self.target = v;
        self.raw = v;
        self.vel = 0.0;
        self.mode = Mode::Idle;
    }

    pub fn animating(&self) -> bool {
        self.mode != Mode::Idle
    }

    /// Wheel input. `step` = pixels per notch (120 units), `max` = largest in-bounds offset,
    /// `view` = visible length (rubber band scale).
    pub fn wheel(&mut self, delta: i32, step: f32, max: f32, view: f32) {
        let now = Instant::now();
        let px = -(delta as f32) / 120.0 * step;
        let precision = delta % 120 != 0 || self.mode == Mode::Track && now.duration_since(self.last_input).as_millis() < TRACK_END_MS;
        if precision {
            if self.mode != Mode::Track {
                // start tracking from what is shown (also out of bounds)
                self.raw = if self.pos < 0.0 {
                    -rubber_inv(-self.pos, view)
                } else if self.pos > max {
                    max + rubber_inv(self.pos - max, view)
                } else {
                    self.pos
                };
                self.vel = 0.0;
            }
            let dt = now.duration_since(self.last_input).as_secs_f32().max(0.004);
            let v = px / dt;
            self.vel = if self.mode == Mode::Track && dt < 0.1 { self.vel * 0.6 + v * 0.4 } else { v };
            self.raw += px;
            self.mode = Mode::Track;
            self.last_input = now;
            self.pos = self.shown(max, view);
        } else {
            // eased steps; at an end the glide overshoots a little and springs back
            let base = if self.mode == Mode::Ease { self.target } else { self.pos.clamp(0.0, max) };
            let mut t = base + px;
            let room = (view * 0.08).min(48.0);
            if max > 0.0 {
                if t < 0.0 {
                    t = -(-t * 0.3).min(room);
                } else if t > max {
                    t = max + ((t - max) * 0.3).min(room);
                }
            } else {
                t = 0.0;
            }
            self.target = t;
            self.mode = Mode::Ease;
            self.last_input = now;
        }
        self.last_tick = now;
        self.last_move = now;
    }

    fn shown(&self, max: f32, view: f32) -> f32 {
        if self.raw < 0.0 {
            -rubber(-self.raw, view)
        } else if self.raw > max {
            max + rubber(self.raw - max, view)
        } else {
            self.raw
        }
    }

    /// Glides to an in-bounds position (keyboard, scroll bar clicks).
    pub fn ease_to(&mut self, v: f32, max: f32) {
        self.target = v.clamp(0.0, max.max(0.0));
        self.mode = Mode::Ease;
        self.last_tick = Instant::now();
    }

    /// Advances the animation. Returns true while it still runs.
    pub fn tick(&mut self, max: f32, view: f32) -> bool {
        let now = Instant::now();
        let dt = now.duration_since(self.last_tick).as_secs_f32().clamp(0.0, 0.05);
        self.last_tick = now;
        let max = max.max(0.0);
        let before = self.pos;
        match self.mode {
            Mode::Idle => {
                if self.pos < 0.0 || self.pos > max {
                    self.mode = Mode::Spring;
                    self.vel = 0.0;
                } else {
                    return false;
                }
            }
            Mode::Ease => {
                let k = 1.0 - (-dt * 16.0).exp();
                self.pos += (self.target - self.pos) * k;
                if (self.target - self.pos).abs() < 0.5 {
                    self.pos = self.target;
                    if self.pos < 0.0 || self.pos > max {
                        self.mode = Mode::Spring;
                        self.vel = 0.0;
                    } else {
                        self.mode = Mode::Idle;
                    }
                }
            }
            Mode::Track => {
                // the device stopped sending: lift-off
                if now.duration_since(self.last_input).as_millis() > TRACK_END_MS {
                    if self.pos < 0.0 || self.pos > max {
                        self.mode = Mode::Spring;
                        self.vel = 0.0;
                    } else if self.vel.abs() > FLING_MIN {
                        self.mode = Mode::Fling;
                    } else {
                        self.mode = Mode::Idle;
                        self.vel = 0.0;
                    }
                }
            }
            Mode::Fling => {
                self.pos += self.vel * dt;
                self.vel *= (-dt * 4.0).exp();
                if self.pos < 0.0 || self.pos > max {
                    // hit an end with speed: the spring takes the rest of the momentum
                    self.vel = self.vel.clamp(-2500.0, 2500.0);
                    self.mode = Mode::Spring;
                } else if self.vel.abs() < 15.0 {
                    self.mode = Mode::Idle;
                    self.vel = 0.0;
                }
            }
            Mode::Spring => {
                let bound = self.pos.clamp(0.0, max);
                let x = self.pos - bound;
                let a = -SPRING_K * x - SPRING_C * self.vel;
                self.vel += a * dt;
                self.pos += self.vel * dt;
                let x2 = self.pos - bound;
                if x2.abs() < 0.5 && self.vel.abs() < 8.0 || (x != 0.0 && x.signum() != x2.signum() && self.vel.abs() < 40.0) {
                    self.pos = bound;
                    self.vel = 0.0;
                    self.mode = Mode::Idle;
                }
            }
        }
        let _ = view;
        if (self.pos - before).abs() > 0.01 {
            self.last_move = now;
        }
        if self.mode != Mode::Track {
            self.raw = self.pos;
        }
        true
    }

    /// The content shrank: pull an idle position back in bounds.
    pub fn limit(&mut self, max: f32) {
        let max = max.max(0.0);
        if self.mode == Mode::Idle && (self.pos < 0.0 || self.pos > max) {
            self.set(self.pos.clamp(0.0, max));
        }
        if self.mode == Mode::Ease {
            self.target = self.target.clamp(-48.0, max + 48.0);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    fn run(s: &mut Scroller, max: f32, ms: u64) {
        for _ in 0..(ms / 8) {
            std::thread::sleep(Duration::from_millis(8));
            s.tick(max, 600.0);
        }
    }

    #[test]
    fn notched_wheel_glides_to_the_step() {
        let mut s = Scroller::default();
        s.wheel(-120, 78.0, 1000.0, 600.0);
        run(&mut s, 1000.0, 600);
        assert!((s.pos - 78.0).abs() < 1.0, "{}", s.pos);
        assert!(!s.animating());
    }

    #[test]
    fn overscroll_springs_back_to_the_end() {
        let mut s = Scroller::default();
        // precision input pulling down at the top: shown with resistance (less than pulled)
        for _ in 0..10 {
            s.wheel(30, 78.0, 1000.0, 600.0);
            std::thread::sleep(Duration::from_millis(8));
        }
        assert!(s.pos < 0.0 && s.pos > -195.0, "{}", s.pos);
        run(&mut s, 1000.0, 1500);
        assert_eq!(s.pos, 0.0);
    }

    #[test]
    fn fling_keeps_moving_after_lift_off_and_stops() {
        let mut s = Scroller::default();
        for _ in 0..10 {
            s.wheel(-40, 78.0, 5000.0, 600.0);
            std::thread::sleep(Duration::from_millis(8));
        }
        let at_lift = s.pos;
        run(&mut s, 5000.0, 2500);
        assert!(s.pos > at_lift + 20.0, "{} {}", s.pos, at_lift);
        assert!(!s.animating());
    }

    #[test]
    fn notched_wheel_bounces_at_the_end() {
        let mut s = Scroller::default();
        s.set(990.0);
        s.wheel(-120, 78.0, 1000.0, 600.0);
        let mut over = 0.0f32;
        for _ in 0..100 {
            std::thread::sleep(Duration::from_millis(8));
            s.tick(1000.0, 600.0);
            over = over.max(s.pos - 1000.0);
        }
        assert!(over > 1.0, "no overshoot");
        assert_eq!(s.pos, 1000.0);
    }
}
