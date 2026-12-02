// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef CLAY_GFX_SHARED_IMAGE_SKITY_SHM_IMAGE_REPRESENTATION_H_
#define CLAY_GFX_SHARED_IMAGE_SKITY_SHM_IMAGE_REPRESENTATION_H_
#include "clay/gfx/shared_image/shared_image_representation.h"
namespace clay {
// Copies a leased SHM frame into owned pixels. Works for Skity software canvases
// and for GPU canvases, which upload the CPU image through their normal cache.
class SkityShmImageRepresentation final : public SkityImageRepresentation {
 public:
  explicit SkityShmImageRepresentation(
      fml::RefPtr<SharedImageRepresentation> representation);
  std::shared_ptr<SkityImage> GetSkityImage() override;
  bool EndRead() override;
  void ConsumeFence(std::unique_ptr<FenceSync> fence) override;
  std::unique_ptr<FenceSync> ProduceFence() override;
 private:
  fml::RefPtr<SharedImageRepresentation> representation_;
};
}  // namespace clay
#endif
