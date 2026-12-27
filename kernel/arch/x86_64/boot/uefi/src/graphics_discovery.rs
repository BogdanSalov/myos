//! Read-only discovery of the current UEFI graphics mode.
use uefi::{
    boot,
    proto::console::gop::{GraphicsOutput, PixelFormat},
};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GraphicsObservation {
    pub width: u32,
    pub height: u32,
    pub stride_bytes: u32,
    pub masks: [u32; 4],
    pub base: u64,
    pub size: u64,
}

impl GraphicsObservation {
    fn new(
        width: usize,
        height: usize,
        stride: usize,
        masks: [u32; 4],
        base: u64,
        size: usize,
    ) -> Option<Self> {
        let width = u32::try_from(width).ok()?;
        let height = u32::try_from(height).ok()?;
        let stride_bytes = u32::try_from(stride.checked_mul(4)?).ok()?;
        let size = u64::try_from(size).ok()?;
        let fb = crate::ubs::platform::Framebuffer {
            instance_id: 1,
            critical: false,
            facility: 1,
            resource: 1,
            offset: 0,
            width,
            height,
            stride: stride_bytes,
            red: masks[0],
            green: masks[1],
            blue: masks[2],
            reserved: masks[3],
        };
        if base == 0
            || !base.is_multiple_of(4)
            || fb.geometry().ok()? > size
            || base.checked_add(size).is_none()
        {
            return None;
        }
        Some(Self {
            width,
            height,
            stride_bytes,
            masks,
            base,
            size,
        })
    }
}

/// A GOP observation is only valid while firmware owns the protocol. UEFI
/// does not guarantee that the framebuffer survives ExitBootServices.
pub fn observe() -> Option<GraphicsObservation> {
    let handle = boot::get_handle_for_protocol::<GraphicsOutput>().ok()?;
    // Not exclusive: that would take the screen from the text console, and an error of
    // the loader could no longer be shown.
    let mut gop = unsafe {
        boot::open_protocol::<GraphicsOutput>(
            boot::OpenProtocolParams { handle, agent: boot::image_handle(), controller: None },
            boot::OpenProtocolAttributes::GetProtocol,
        )
    }
    .ok()?;
    let mode = gop.current_mode_info();
    let masks = match mode.pixel_format() {
        PixelFormat::Rgb => [0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000],
        PixelFormat::Bgr => [0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000],
        PixelFormat::Bitmask => {
            let m = mode.pixel_bitmask()?;
            [m.red, m.green, m.blue, m.reserved]
        }
        PixelFormat::BltOnly => return None,
    };
    let (width, height) = mode.resolution();
    let mut buffer = gop.frame_buffer();
    GraphicsObservation::new(
        width,
        height,
        mode.stride(),
        masks,
        buffer.as_mut_ptr() as u64,
        buffer.size(),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn reject_unusable_graphics_observations() {
        let masks = [0xff, 0xff00, 0xff0000, 0xff000000];
        assert!(GraphicsObservation::new(640, 480, 640, masks, 0x1000, 640 * 480 * 4).is_some());
        assert!(GraphicsObservation::new(640, 480, 639, masks, 0x1000, 640 * 480 * 4).is_none());
        assert!(GraphicsObservation::new(640, 480, 640, masks, 0x1000, 1).is_none());
        assert!(
            GraphicsObservation::new(640, 480, 640, [0xff; 4], 0x1000, 640 * 480 * 4).is_none()
        );
        assert!(GraphicsObservation::new(640, 480, usize::MAX, masks, 0x1000, 1).is_none());
    }
}
