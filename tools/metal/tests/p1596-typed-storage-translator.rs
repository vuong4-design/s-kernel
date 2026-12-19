// SPDX-License-Identifier: MIT
// Build and link the patched translator's output under an actual CPU format table with
// the aggregate feature removed. The separate Vulkan probe checks pixel bytes on the ICD.
use ash::{vk, Entry};
use metal2vulkan::{Budget, device::{ApiVersion, Device, DeviceDescription, DevicePolicy, FormatUsage, VkFeature},
    error::{Error, Feature}, pipeline::{EntryDescriptor, EntryRef, LoweringInputs, SlotClass, SlotRef,
    AliasView, Stage, StorageImageChoice, StorageImageClass}, vk::Format};

fn main() {
    let bitcode = std::fs::read(std::env::args_os().nth(1).expect("AIR bitcode path")).expect("bitcode");
    let mut desc = unsafe {
        let entry = Entry::load().expect("Vulkan loader");
        let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_2);
        let instance = entry.create_instance(&vk::InstanceCreateInfo::default().application_info(&app), None)
            .expect("instance");
        let pd = instance.enumerate_physical_devices().expect("devices").into_iter().find(|&pd|
            instance.get_physical_device_properties(pd).device_type == vk::PhysicalDeviceType::CPU)
            .expect("CPU ICD required");
        let description = DeviceDescription::query(&instance, pd, ApiVersion::V1_2).expect("description");
        instance.destroy_instance(None);
        description
    };
    desc.features.remove(&VkFeature::ShaderStorageImageExtendedFormats);
    let profile = |desc| Device::new(desc, DevicePolicy::default()).expect("compile device");
    let device = profile(desc.clone());
    let p = device.profile();
    assert!(!p.images().storage_extended_formats);
    for (format, image_format) in [(Format::R16_SFLOAT,9), (Format::R8_UNORM,15)] {
        let inputs = |index| {
            let mut inputs = LoweringInputs::new();
            inputs.storage_images.insert(SlotRef { stage: Stage::Kernel, class: SlotClass::Texture, index },
                StorageImageChoice::new(format, StorageImageClass::Identity));
            inputs
        };
        let d = EntryDescriptor::new(&bitcode, EntryRef::Name("store0"));
        assert!(p.supports_format(format, FormatUsage::StorageImage));
        let (ok, _) = p.compile_entry(&d, &inputs(0), &Budget::standard());
        let ok = ok.expect("slot 0 typed store should pass both compiler gates");
        let module = p.link_standalone(&ok).expect("typed linked SPIR-V");
        let mut words = &module.words[5..];
        let (mut cap, mut ty, mut op) = (false, false, false);
        while let Some(&first) = words.first() {
            let (kind, count) = (first & 0xffff, (first >> 16) as usize);
            let inst = &words[..count];
            cap |= kind == 17 && inst[1] == 49;
            ty |= kind == 25 && inst[7] == 2 && inst[8] == image_format;
            op |= kind == 99;
            words = &words[count..];
        }
        assert!(cap && ty && op, "{format:?}: missing capability, typed OpTypeImage or OpImageWrite");
        let unsupported = |err| matches!(err, Error::Unsupported(u) if u.feature == Feature::Format);
        let d1 = EntryDescriptor::new(&bitcode, EntryRef::Name("store1"));
        let (other_slot, _) = p.compile_entry(&d1, &inputs(1), &Budget::standard());
        assert!(other_slot.err().is_some_and(unsupported), "{format:?}: wrong slot must refuse");
        let drw = EntryDescriptor::new(&bitcode, EntryRef::Name("rw0"));
        let (read_write, _) = p.compile_entry(&drw, &inputs(0), &Budget::standard());
        assert!(read_write.err().is_some_and(unsupported), "{format:?}: read/write must refuse");
        let mut aliased = inputs(0);
        aliased.storage_images.values_mut().next().unwrap().alias = Some(AliasView::new(Format::R8_UINT));
        let (alias, _) = p.compile_entry(&d, &aliased, &Budget::standard());
        assert!(alias.err().is_some_and(unsupported), "{format:?}: alias must refuse");
        let mut absent = desc.clone();
        absent.formats.formats.remove(&format);
        let absent = profile(absent);
        let (no_format, _) = absent.profile().compile_entry(&d, &inputs(0), &Budget::standard());
        assert!(no_format.err().is_some_and(unsupported), "{format:?}: absent per-format support must refuse");
        println!("PASS {format:?} typed emit/link on slot0; slot1, read/write, alias and missing format refused");
    }
}
