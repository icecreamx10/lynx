// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#include "clay/gfx/shared_image/skity_shm_image_representation.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <cmath>
#include "clay/gfx/shared_image/fence_sync.h"
#include "clay/gfx/shared_image/shared_image_backing.h"
#include "clay/gfx/skity/skity_image.h"
#include "skity/io/data.hpp"
#include "skity/io/pixmap.hpp"
namespace clay {
SkityShmImageRepresentation::SkityShmImageRepresentation(
    fml::RefPtr<SharedImageRepresentation> representation)
    : SkityImageRepresentation(fml::Ref(representation->GetBacking())),
      representation_(std::move(representation)) {}
std::shared_ptr<SkityImage> SkityShmImageRepresentation::GetSkityImage() {
  ClaySharedImageReadResult result{};
  if (!representation_->BeginRead(&result)) return nullptr;
  auto release = [&] {
    if (result.type == kClaySharedImageRepresentationTypeShm &&
        result.shm_image.destruction_callback)
      result.shm_image.destruction_callback(result.shm_image.user_data);
  };
  const auto size = GetSize();
  if (result.type != kClaySharedImageRepresentationTypeShm ||
      !std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0 || size.y <= 0 || size.x > 8192 || size.y > 8192) {
    release(); return nullptr;
  }
  const auto width = static_cast<uint32_t>(size.x);
  const auto height = static_cast<uint32_t>(size.y);
  const size_t bytes = static_cast<size_t>(width) * height * 4;
  struct stat info{};
  if (fstat(result.shm_image.shm_fd, &info) != 0 || info.st_size < 0 ||
      static_cast<size_t>(info.st_size) < bytes) {
    release(); return nullptr;
  }
  void* mapped = mmap(nullptr, bytes, PROT_READ, MAP_SHARED,
                      result.shm_image.shm_fd, 0);
  if (mapped == MAP_FAILED) { release(); return nullptr; }
  auto data = skity::Data::MakeWithCopy(mapped, bytes);
  munmap(mapped, bytes);
  release();
  auto color = GetBacking()->GetPixelFormat() ==
      SharedImageBacking::PixelFormat::kNative8888 ? skity::ColorType::kBGRA :
                                                   skity::ColorType::kRGBA;
  auto pixmap = std::make_shared<skity::Pixmap>(
      std::move(data), static_cast<size_t>(width)*4, width, height,
      skity::AlphaType::kPremul_AlphaType, color);
  return std::make_shared<SkityImage>(skity::Image::MakeImage(std::move(pixmap)));
}
bool SkityShmImageRepresentation::EndRead() { return representation_->EndRead(); }
void SkityShmImageRepresentation::ConsumeFence(std::unique_ptr<FenceSync> fence) {
  representation_->ConsumeFence(std::move(fence));
}
std::unique_ptr<FenceSync> SkityShmImageRepresentation::ProduceFence() {
  return representation_->ProduceFence();
}
}  // namespace clay
