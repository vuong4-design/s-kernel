// SPDX-License-Identifier: MIT
// CPU ICD control only. This verifies Vulkan's typed-write contract with the global
// feature explicitly disabled; it cannot qualify PanVK, Mali or the Pride UI.
use ash::{vk, Entry};
use std::ffi::CStr;
const USAGE: vk::ImageUsageFlags = vk::ImageUsageFlags::from_raw(15);

fn op(words: &mut Vec<u32>, code: u16, args: &[u32]) {
    words.push((((args.len() + 1) as u32) << 16) | u32::from(code));
    words.extend_from_slice(args);
}

// 1x1 compute group: imageStore(img, ivec2(1), vec4(value)), typed, write only.
// Give exactly one marker a distinct value and leave the 15 cleared texels untouched.
fn module(format: u32, value: f32) -> Vec<u32> {
    let mut w = vec![0x0723_0203, 0x0001_0000, 0, 18, 0];
    for (code, args) in [
        (17, &[1][..]),                          // OpCapability Shader
        (17, &[49]),                             // OpCapability StorageImageExtendedFormats
        (14, &[0, 1]),                           // Logical GLSL450
        (15, &[5, 14, 0x6e69_616d, 0]),          // GLCompute %main "main"
        (16, &[14, 17, 1, 1, 1]),                // LocalSize
        (71, &[13, 34, 0]),                      // DescriptorSet 0
        (71, &[13, 33, 0]),                      // Binding 0
        (71, &[13, 25]),                         // NonReadable
        (19, &[1]),                              // void
        (33, &[2, 1]),                           // () -> void
        (22, &[3, 32]),                          // float
        (21, &[4, 32, 1]),                       // int
        (23, &[5, 4, 2]),                        // ivec2
        (23, &[6, 3, 4]),                        // vec4
        (25, &[7, 3, 1, 0, 0, 0, 2, format]),    // 2D storage OpTypeImage
        (32, &[8, 0, 7]),                        // ptr UniformConstant image
        (43, &[4, 9, 1]),                        // const int 1
        (44, &[5, 10, 9, 9]),                    // ivec2(1)
        (43, &[3, 11, value.to_bits()]),
        (44, &[6, 12, 11, 11, 11, 11]),
        (59, &[8, 13, 0]),                       // global image
        (54, &[1, 14, 0, 2]),
        (248, &[15]),
        (61, &[7, 16, 13]),
        (99, &[16, 10, 12]),                     // OpImageWrite
        (253, &[]),
        (56, &[]),
    ] {
        op(&mut w, code, args);
    }
    w
}

unsafe fn test(
    instance: &ash::Instance, pd: vk::PhysicalDevice, dev: &ash::Device, qf: u32, queue: vk::Queue,
    format: vk::Format, flags: vk::ImageCreateFlags, list: &[vk::Format], spv: u32, value: f32,
    clear: &[u8], pixel: &[u8],
) {
    let size = vk::Extent3D { width: 4, height: 4, depth: 1 };
    let range = vk::ImageSubresourceRange::default().aspect_mask(vk::ImageAspectFlags::COLOR)
        .level_count(1).layer_count(1);
    let feature = instance.get_physical_device_format_properties(pd, format);
    assert!(feature.optimal_tiling_features.contains(vk::FormatFeatureFlags::STORAGE_IMAGE));
    let mut query_list = vk::ImageFormatListCreateInfo::default().view_formats(list);
    let mut query = vk::PhysicalDeviceImageFormatInfo2::default().format(format)
        .ty(vk::ImageType::TYPE_2D).tiling(vk::ImageTiling::OPTIMAL).usage(USAGE).flags(flags);
    if !list.is_empty() {
        query = query.push_next(&mut query_list);
    }
    let mut props = vk::ImageFormatProperties2::default();
    instance.get_physical_device_image_format_properties2(pd, &query, &mut props).expect("exact image query");
    let props = props.image_format_properties;
    assert!(props.sample_counts.contains(vk::SampleCountFlags::TYPE_1)
        && props.max_extent.width >= size.width && props.max_extent.height >= size.height
        && props.max_array_layers >= 1 && props.max_mip_levels >= 1);
    let mut create_list = vk::ImageFormatListCreateInfo::default().view_formats(list);
    let mut cfg = vk::ImageCreateInfo::default().image_type(vk::ImageType::TYPE_2D).format(format)
        .extent(size).mip_levels(1).array_layers(1).samples(vk::SampleCountFlags::TYPE_1)
        .tiling(vk::ImageTiling::OPTIMAL).usage(USAGE).flags(flags);
    if !list.is_empty() {
        cfg = cfg.push_next(&mut create_list);
    }
    let image = dev.create_image(&cfg, None).expect("image");
    let mem = instance.get_physical_device_memory_properties(pd);
    let allocate = |req: vk::MemoryRequirements, bits: vk::MemoryPropertyFlags| {
        let index = (0..mem.memory_type_count).find(|&i|
            req.memory_type_bits & (1 << i) != 0 && mem.memory_types[i as usize].property_flags.contains(bits))
            .expect("memory type");
        dev.allocate_memory(&vk::MemoryAllocateInfo::default().allocation_size(req.size).memory_type_index(index), None)
            .expect("allocate")
    };
    let img_mem = allocate(dev.get_image_memory_requirements(image), vk::MemoryPropertyFlags::empty());
    dev.bind_image_memory(image, img_mem, 0).expect("bind image");
    let mut u = vk::ImageViewUsageCreateInfo::default().usage(vk::ImageUsageFlags::STORAGE);
    let view = dev.create_image_view(&vk::ImageViewCreateInfo::default().image(image)
        .view_type(vk::ImageViewType::TYPE_2D).format(format).subresource_range(range).push_next(&mut u),
        None).expect("storage view");

    let binding = [vk::DescriptorSetLayoutBinding::default().binding(0)
        .descriptor_count(1).descriptor_type(vk::DescriptorType::STORAGE_IMAGE)
        .stage_flags(vk::ShaderStageFlags::COMPUTE)];
    let set_layout = dev.create_descriptor_set_layout(&vk::DescriptorSetLayoutCreateInfo::default()
        .bindings(&binding), None).expect("set layout");
    let layouts = [set_layout];
    let layout = dev.create_pipeline_layout(&vk::PipelineLayoutCreateInfo::default().set_layouts(&layouts),
        None).expect("pipeline layout");
    let pool_sizes = [vk::DescriptorPoolSize { ty: vk::DescriptorType::STORAGE_IMAGE, descriptor_count: 1 }];
    let descriptor_pool = dev.create_descriptor_pool(&vk::DescriptorPoolCreateInfo::default().max_sets(1)
        .pool_sizes(&pool_sizes), None).expect("descriptor pool");
    let sets = dev.allocate_descriptor_sets(&vk::DescriptorSetAllocateInfo::default()
        .descriptor_pool(descriptor_pool).set_layouts(&layouts)).expect("sets");
    let infos = [vk::DescriptorImageInfo::default().image_view(view).image_layout(vk::ImageLayout::GENERAL)];
    dev.update_descriptor_sets(&[vk::WriteDescriptorSet::default().dst_set(sets[0]).dst_binding(0)
        .descriptor_type(vk::DescriptorType::STORAGE_IMAGE).image_info(&infos)], &[]);
    let words = module(spv, value);
    let shader = dev.create_shader_module(&vk::ShaderModuleCreateInfo::default().code(&words), None)
        .expect("shader module");
    let stage = vk::PipelineShaderStageCreateInfo::default().stage(vk::ShaderStageFlags::COMPUTE)
        .module(shader).name(c"main");
    let pipeline = dev.create_compute_pipelines(vk::PipelineCache::null(),
        &[vk::ComputePipelineCreateInfo::default().stage(stage).layout(layout)], None)
        .expect("compute pipeline")[0];

    let readback = dev.create_buffer(&vk::BufferCreateInfo::default().size(128)
        .usage(vk::BufferUsageFlags::TRANSFER_DST), None).expect("readback");
    let buf_mem = allocate(dev.get_buffer_memory_requirements(readback),
        vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT);
    dev.bind_buffer_memory(readback, buf_mem, 0).expect("bind buffer");
    let mapped = dev.map_memory(buf_mem, 0, 128, vk::MemoryMapFlags::empty()).expect("map").cast::<u8>();
    std::ptr::write_bytes(mapped, 0xa5, 128);

    let pool = dev.create_command_pool(&vk::CommandPoolCreateInfo::default().queue_family_index(qf),
        None).expect("command pool");
    let cmd = dev.allocate_command_buffers(&vk::CommandBufferAllocateInfo::default()
        .command_pool(pool).level(vk::CommandBufferLevel::PRIMARY).command_buffer_count(1))
        .expect("commands")[0];
    dev.begin_command_buffer(cmd, &vk::CommandBufferBeginInfo::default()).expect("begin");
    let barrier = |src, dst, before, after, from, to| {
        let img = vk::ImageMemoryBarrier::default().image(image).subresource_range(range)
            .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED).dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
            .old_layout(before).new_layout(after).src_access_mask(from).dst_access_mask(to);
        dev.cmd_pipeline_barrier(cmd, src, dst, vk::DependencyFlags::empty(), &[], &[], &[img]);
    };
    use vk::{AccessFlags as A, ImageLayout as L, PipelineStageFlags as S};
    barrier(S::TOP_OF_PIPE, S::TRANSFER, L::UNDEFINED, L::GENERAL, A::empty(), A::TRANSFER_WRITE);
    dev.cmd_clear_color_image(cmd, image, L::GENERAL, &vk::ClearColorValue { float32: [1.0; 4] }, &[range]);
    barrier(S::TRANSFER, S::COMPUTE_SHADER, L::GENERAL, L::GENERAL, A::TRANSFER_WRITE, A::SHADER_WRITE);
    dev.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipeline);
    dev.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, layout, 0, &sets, &[]);
    dev.cmd_dispatch(cmd, 1, 1, 1);
    barrier(S::TRANSFER | S::COMPUTE_SHADER, S::TRANSFER, L::GENERAL, L::TRANSFER_SRC_OPTIMAL,
        A::TRANSFER_WRITE | A::SHADER_WRITE, A::TRANSFER_READ);
    let layers = vk::ImageSubresourceLayers::default().aspect_mask(vk::ImageAspectFlags::COLOR).layer_count(1);
    dev.cmd_copy_image_to_buffer(cmd, image, L::TRANSFER_SRC_OPTIMAL, readback,
        &[vk::BufferImageCopy::default().buffer_offset(16).buffer_row_length(8).buffer_image_height(4)
            .image_subresource(layers).image_extent(size)]);
    let visible = vk::MemoryBarrier::default().src_access_mask(A::TRANSFER_WRITE).dst_access_mask(A::HOST_READ);
    dev.cmd_pipeline_barrier(cmd, S::TRANSFER, S::HOST, vk::DependencyFlags::empty(), &[visible], &[], &[]);
    dev.end_command_buffer(cmd).expect("end cmd");
    let fence = dev.create_fence(&vk::FenceCreateInfo::default(), None).expect("fence");
    let cmds = [cmd];
    dev.queue_submit(queue, &[vk::SubmitInfo::default().command_buffers(&cmds)], fence).expect("submit");
    dev.wait_for_fences(&[fence], true, 5_000_000_000).expect("wait fence");

    let mut expected = [0xa5u8; 128];
    let bpp = clear.len();
    for y in 0..4 {
        for x in 0..4 {
            let offset = 16 + (y*8 + x)*bpp;
            expected[offset..offset+bpp].copy_from_slice(if (x, y) == (1,1) { pixel } else { clear });
        }
    }
    assert_eq!(std::slice::from_raw_parts(mapped, 128), expected, "{format:?} image bytes and canaries");
    println!("PASS {format:?} flags={} list_len={}: all 16 pixels + padding/prefix/suffix canaries", flags.as_raw(), list.len());

    dev.destroy_fence(fence, None);
    dev.destroy_command_pool(pool, None);
    dev.unmap_memory(buf_mem);
    dev.destroy_buffer(readback, None);
    dev.free_memory(buf_mem, None);
    dev.destroy_pipeline(pipeline, None);
    dev.destroy_shader_module(shader, None);
    dev.destroy_descriptor_pool(descriptor_pool, None);
    dev.destroy_pipeline_layout(layout, None);
    dev.destroy_descriptor_set_layout(set_layout, None);
    dev.destroy_image_view(view, None);
    dev.destroy_image(image, None);
    dev.free_memory(img_mem, None);
}

fn main() {
    unsafe {
        let entry = Entry::load().expect("Vulkan loader");
        let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_2);
        let instance = entry.create_instance(&vk::InstanceCreateInfo::default().application_info(&app), None)
            .expect("create instance");
        let pd = instance.enumerate_physical_devices().expect("devices").into_iter().find(|&pd|
            instance.get_physical_device_properties(pd).device_type == vk::PhysicalDeviceType::CPU)
            .expect("CPU ICD required (set VK_ICD_FILENAMES to Lavapipe)");
        let props = instance.get_physical_device_properties(pd);
        assert!(props.api_version >= vk::API_VERSION_1_2);
        let name = CStr::from_ptr(props.device_name.as_ptr()).to_string_lossy();
        let qf = instance.get_physical_device_queue_family_properties(pd).iter().position(|p|
            p.queue_count != 0 && p.queue_flags.contains(vk::QueueFlags::COMPUTE)).expect("compute family") as u32;
        let queues = [vk::DeviceQueueCreateInfo::default().queue_family_index(qf).queue_priorities(&[1.0])];
        let features = vk::PhysicalDeviceFeatures::default().shader_storage_image_extended_formats(false);
        let device = instance.create_device(pd, &vk::DeviceCreateInfo::default()
            .queue_create_infos(&queues).enabled_features(&features), None).expect("device");
        let queue = device.get_device_queue(qf, 0);
        println!("{name}: shaderStorageImageExtendedFormats not enabled");
        test(&instance, pd, &device, qf, queue, vk::Format::R16_SFLOAT, vk::ImageCreateFlags::empty(),
            &[], 9, 0.5, &0x3c00_u16.to_le_bytes(), &0x3800_u16.to_le_bytes());
        for list in [&[][..], &[vk::Format::R8_UNORM][..]] {
            test(&instance, pd, &device, qf, queue, vk::Format::R8_UNORM, vk::ImageCreateFlags::MUTABLE_FORMAT,
                list, 15, 0.2, &[255], &[51]);
        }
        device.destroy_device(None);
        instance.destroy_instance(None);
    }
}
