/*
 * Copyright 2024, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef GENERIC_VIDEO_SPLASH_H
#define GENERIC_VIDEO_SPLASH_H


#include <SupportDefs.h>


// Which logo variant to use: the full-size one from kSplashLogo*, or (if
// provided by generate_boot_screen) a smaller kSplashLogoReduced* or an
// almost-blank kSplashLogoEmpty*, chosen so the logo never gets cropped on
// a framebuffer smaller than the full logo's native size.
enum splash_logo_tier {
	SPLASH_LOGO_FULL,
	SPLASH_LOGO_REDUCED,
	SPLASH_LOGO_EMPTY
};


static inline splash_logo_tier
splash_logo_select_tier(uint32 screenWidth, uint32 screenHeight, uint8 depth)
{
	if (depth == 8) {
		// The reduced/empty variants only ship a 24-bit version: using them
		// here would require a second 8-bit palette, which would conflict
		// with the one shared with the icons. Keep the legacy crop behavior
		// for this legacy VGA case.
		return SPLASH_LOGO_FULL;
	}

	if (screenWidth >= kSplashLogoWidth && screenHeight >= kSplashLogoHeight)
		return SPLASH_LOGO_FULL;

#ifdef HAVE_SPLASH_LOGO_REDUCED
	if (screenWidth >= kSplashLogoReducedWidth
			&& screenHeight >= kSplashLogoReducedHeight) {
		return SPLASH_LOGO_REDUCED;
	}
#endif

#ifdef HAVE_SPLASH_LOGO_EMPTY
	return SPLASH_LOGO_EMPTY;
#else
	return SPLASH_LOGO_FULL;
#endif
}


static inline uint16
splash_logo_tier_width(splash_logo_tier tier)
{
	switch (tier) {
#ifdef HAVE_SPLASH_LOGO_REDUCED
		case SPLASH_LOGO_REDUCED:
			return kSplashLogoReducedWidth;
#endif
#ifdef HAVE_SPLASH_LOGO_EMPTY
		case SPLASH_LOGO_EMPTY:
			return kSplashLogoEmptyWidth;
#endif
		default:
			return kSplashLogoWidth;
	}
}


static inline uint16
splash_logo_tier_height(splash_logo_tier tier)
{
	switch (tier) {
#ifdef HAVE_SPLASH_LOGO_REDUCED
		case SPLASH_LOGO_REDUCED:
			return kSplashLogoReducedHeight;
#endif
#ifdef HAVE_SPLASH_LOGO_EMPTY
		case SPLASH_LOGO_EMPTY:
			return kSplashLogoEmptyHeight;
#endif
		default:
			return kSplashLogoHeight;
	}
}


void
compute_splash_logo_placement(uint32 screenWidth, uint32 screenHeight,
	uint8 depth, int& width, int& height, int& x, int& y)
{
	splash_logo_tier tier = splash_logo_select_tier(screenWidth, screenHeight,
		depth);
	uint16 logoWidth = splash_logo_tier_width(tier);
	uint16 logoHeight = splash_logo_tier_height(tier);
	uint16 iconsHalfHeight = kSplashIconsHeight / 2;

	width = min_c(logoWidth, screenWidth);
	height = min_c(uint32(logoHeight) + iconsHalfHeight,
		screenHeight);
	int placementX = max_c(0, min_c(100, kSplashLogoPlacementX));
	int placementY = max_c(0, min_c(100, kSplashLogoPlacementY));

	x = (screenWidth - width) * placementX / 100;
	y = (screenHeight - height) * placementY / 100;

	height = min_c(logoHeight, screenHeight);
}


void
compute_splash_icons_placement(uint32 screenWidth, uint32 screenHeight,
	uint8 depth, int& width, int& height, int& x, int& y)
{
	splash_logo_tier tier = splash_logo_select_tier(screenWidth, screenHeight,
		depth);
	uint16 logoHeight = splash_logo_tier_height(tier);
	uint16 iconsHalfHeight = kSplashIconsHeight / 2;

	width = min_c(kSplashIconsWidth, screenWidth);
	height = min_c(uint32(logoHeight) + iconsHalfHeight,
		screenHeight);
	int placementX = max_c(0, min_c(100, kSplashIconsPlacementX));
	int placementY = max_c(0, min_c(100, kSplashIconsPlacementY));

	x = (screenWidth - width) * placementX / 100;
	y = logoHeight + (screenHeight - height)
		* placementY / 100;

	height = min_c(iconsHalfHeight, screenHeight);
}


#endif	/* GENERIC_VIDEO_SPLASH_H */
