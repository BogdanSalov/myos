//! Assembly-backed fatal exception entry points for the initial x86_64 profile.
//!
//! These handlers intentionally never return and never inspect the hardware
//! exception frame. They are safe for vectors with and without error codes.

core::arch::global_asm!(include_str!("exception_stubs.S"));

unsafe extern "C" {
    fn ubs_exception_0();
    fn ubs_exception_1();
    fn ubs_exception_2();
    fn ubs_exception_3();
    fn ubs_exception_4();
    fn ubs_exception_5();
    fn ubs_exception_6();
    fn ubs_exception_7();
    fn ubs_exception_8();
    fn ubs_exception_9();
    fn ubs_exception_10();
    fn ubs_exception_11();
    fn ubs_exception_12();
    fn ubs_exception_13();
    fn ubs_exception_14();
    fn ubs_exception_15();
    fn ubs_exception_16();
    fn ubs_exception_17();
    fn ubs_exception_18();
    fn ubs_exception_19();
    fn ubs_exception_20();
    fn ubs_exception_21();
    fn ubs_exception_22();
    fn ubs_exception_23();
    fn ubs_exception_24();
    fn ubs_exception_25();
    fn ubs_exception_26();
    fn ubs_exception_27();
    fn ubs_exception_28();
    fn ubs_exception_29();
    fn ubs_exception_30();
    fn ubs_exception_31();
}

/// Returns the exact code addresses to place in IDT vectors 0..31.
/// The containing EFI image must remain mapped executable until Auren
/// replaces this early exception state.
pub fn handler_addresses() -> [u64; 32] {
    [
        ubs_exception_0 as *const () as usize as u64,
        ubs_exception_1 as *const () as usize as u64,
        ubs_exception_2 as *const () as usize as u64,
        ubs_exception_3 as *const () as usize as u64,
        ubs_exception_4 as *const () as usize as u64,
        ubs_exception_5 as *const () as usize as u64,
        ubs_exception_6 as *const () as usize as u64,
        ubs_exception_7 as *const () as usize as u64,
        ubs_exception_8 as *const () as usize as u64,
        ubs_exception_9 as *const () as usize as u64,
        ubs_exception_10 as *const () as usize as u64,
        ubs_exception_11 as *const () as usize as u64,
        ubs_exception_12 as *const () as usize as u64,
        ubs_exception_13 as *const () as usize as u64,
        ubs_exception_14 as *const () as usize as u64,
        ubs_exception_15 as *const () as usize as u64,
        ubs_exception_16 as *const () as usize as u64,
        ubs_exception_17 as *const () as usize as u64,
        ubs_exception_18 as *const () as usize as u64,
        ubs_exception_19 as *const () as usize as u64,
        ubs_exception_20 as *const () as usize as u64,
        ubs_exception_21 as *const () as usize as u64,
        ubs_exception_22 as *const () as usize as u64,
        ubs_exception_23 as *const () as usize as u64,
        ubs_exception_24 as *const () as usize as u64,
        ubs_exception_25 as *const () as usize as u64,
        ubs_exception_26 as *const () as usize as u64,
        ubs_exception_27 as *const () as usize as u64,
        ubs_exception_28 as *const () as usize as u64,
        ubs_exception_29 as *const () as usize as u64,
        ubs_exception_30 as *const () as usize as u64,
        ubs_exception_31 as *const () as usize as u64,
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn all_exception_symbols_have_nonzero_addresses() {
        let handlers = handler_addresses();
        assert!(handlers.iter().all(|address| *address != 0));
        for pair in handlers.windows(2) {
            assert_ne!(pair[0], pair[1]);
        }
    }
}
