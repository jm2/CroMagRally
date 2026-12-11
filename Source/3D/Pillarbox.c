/****************************/
/*   PILLARBOX.C            */
/* (c)2022 Iliyas Jorio     */
/****************************/

#include "game.h"

static MOMaterialObject*	gPillarboxMaterial = nil;
static float				gPillarboxBrightness = 0;

void DisposePillarboxMaterial(void)
{
	if (gPillarboxMaterial)
	{
		MO_DisposeObjectReference(gPillarboxMaterial);
		gPillarboxMaterial = nil;
	}
}

static void DrawPillarbox(ObjNode* objNode)
{
	// Get dimensions of 0th viewport
	int vpw = gGameView->panes[0].vpw;
	int vph = gGameView->panes[0].vph;

	// Don't draw if it's not gonna be visible
	if (gGameView->pillarboxRatio <= 0
		|| (vpw == gGameWindowWidth && vph == gGameWindowHeight))
	{
		return;
	}

	// 2D state should have been set for us by STATUS_BITS_FOR_2D and ObjNode::Projection.

	MO_DrawMaterial(gPillarboxMaterial);

	float shadowOpacity = 0.99f;
	float shadowThickness = 0.11f;
	float z = 0;
	float textureAR = 1024.0f / 768.0f;

	// See if pillarbox brightness should track global fade brightness
	// (Force tracking if we're not at full brightness already)
	if (gPillarboxBrightness < 1.0 || gGameView->fadePillarbox)
		gPillarboxBrightness = gGammaFadePercent;

	if (vph == gGameWindowHeight) // widescreen
	{
		float stripeW = 0.5f * (gGameWindowWidth - vpw);
		float stripeAR = stripeW / gGameWindowHeight;
		float texRegionAR = textureAR / 2;

		float qB = -1;
		float qT = 1;
		float qL1 = (1.0f - stripeW / (0.5f * gGameWindowWidth));
		float qR1 = 1.0f;
		float qR2 = -qL1;
		float qL2 = -1.0f;
		float qL3 = qR2 - shadowThickness;  // shadow
		float qR3 = qL1 + shadowThickness;

		float tcT, tcB, tcL1, tcR1, tcL2, tcR2;
		if (stripeAR <= texRegionAR)
		{
			// padding stripe is narrower than texture -- keep height, crop sides
			tcB = 1;
			tcT = 0;
			tcL1 = .5f;
			tcR1 = .5f + .5f * (stripeAR / texRegionAR);
			tcL2 = .5f - .5f * (stripeAR / texRegionAR);
			tcR2 = .5f;
		}
		else
		{
			// ultra-wide -- pin image to bottom and crop sides
			tcB = 1;
			tcT = 1 - (texRegionAR / stripeAR);
			tcL1 = .5f;
			tcR1 = 1;
			tcL2 = 0;
			tcR2 = .5f;
		}

		OGL_SetColor(gPillarboxBrightness, gPillarboxBrightness, gPillarboxBrightness, 1);
		const OGLImmediateVertex texQuads[8] = {
			{ qL1, qB, z, tcL1, tcB, 1, 1, 1, 1 },		// Quad 1 (right)
			{ qR1, qB, z, tcR1, tcB, 1, 1, 1, 1 },
			{ qR1, qT, z, tcR1, tcT, 1, 1, 1, 1 },
			{ qL1, qT, z, tcL1, tcT, 1, 1, 1, 1 },
			{ qL2, qB, z, tcL2, tcB, 1, 1, 1, 1 },		// Quad 2 (left)
			{ qR2, qB, z, tcR2, tcB, 1, 1, 1, 1 },
			{ qR2, qT, z, tcR2, tcT, 1, 1, 1, 1 },
			{ qL2, qT, z, tcL2, tcT, 1, 1, 1, 1 },
		};
		OGL_DrawQuads(texQuads, 2, false);

		OGL_SetBlend(true);
		OGL_SetTexturing(false);
		const OGLImmediateVertex shadowQuads[8] = {
			{ qL1, qT, z, 0, 0, 0, 0, 0, shadowOpacity },	// Quad 1 (right)
			{ qL1, qB, z, 0, 0, 0, 0, 0, shadowOpacity },
			{ qR3, qB, z, 0, 0, 0, 0, 0, 0 },
			{ qR3, qT, z, 0, 0, 0, 0, 0, 0 },
			{ qL3, qT, z, 0, 0, 0, 0, 0, 0 },				// Quad 2 (left)
			{ qL3, qB, z, 0, 0, 0, 0, 0, 0 },
			{ qR2, qB, z, 0, 0, 0, 0, 0, shadowOpacity },
			{ qR2, qT, z, 0, 0, 0, 0, 0, shadowOpacity },
		};
		OGL_DrawQuads(shadowQuads, 2, true);
	}
	else // tallscreen
	{
		float stripeH = 0.5f * (gGameWindowHeight - vph);
		float stripeAR = gGameWindowWidth / stripeH;
		float texRegionAR = textureAR * 2;

		float qL = -1.0f;
		float qR = 1.0f;
		float qB1 = (1.0f - stripeH / (0.5f * gGameWindowHeight));
		float qT1 = 1.0;
		float qB2 = -1.0;
		float qT2 = -qB1;
		float qB3 = qT2 - shadowThickness;  // shadow
		float qT3 = qB1 + shadowThickness;

		float tcL, tcR, tcT1, tcB1, tcT2, tcB2;
		if (stripeAR <= texRegionAR)
		{
			// keep height, crop left/right
			float invZoom = stripeAR / texRegionAR;
			tcL =     (1 - invZoom) * 0.5f;
			tcR = 1 - (1 - invZoom) * 0.5f;
			tcT1 = 0.0f; // pin top
			tcB1 = 0.5f; // pin bottom
			tcT2 = 0.5f;
			tcB2 = 1.0f;
		}
		else
		{
			// keep width, crop top/bottom
			float zoom = texRegionAR / stripeAR;
			tcL = 0;
			tcR = 1;
			tcT1 = 0.5f - .5f * zoom;
			tcB1 = 0.5f;
			tcT2 = 0.5f;
			tcB2 = 0.5f + .5f * zoom;
		}

		OGL_SetColor(gPillarboxBrightness, gPillarboxBrightness, gPillarboxBrightness, 1);
		const OGLImmediateVertex texQuads[8] = {
			{ qL, qB1, z, tcL, tcB1, 1, 1, 1, 1 },		// Quad 1 (top)
			{ qR, qB1, z, tcR, tcB1, 1, 1, 1, 1 },
			{ qR, qT1, z, tcR, tcT1, 1, 1, 1, 1 },
			{ qL, qT1, z, tcL, tcT1, 1, 1, 1, 1 },
			{ qL, qB2, z, tcL, tcB2, 1, 1, 1, 1 },		// Quad 2 (bottom)
			{ qR, qB2, z, tcR, tcB2, 1, 1, 1, 1 },
			{ qR, qT2, z, tcR, tcT2, 1, 1, 1, 1 },
			{ qL, qT2, z, tcL, tcT2, 1, 1, 1, 1 },
		};
		OGL_DrawQuads(texQuads, 2, false);

		OGL_SetBlend(true);
		OGL_SetTexturing(false);
		const OGLImmediateVertex shadowQuads[8] = {
			{ qL, qB1, z, 0, 0, 0, 0, 0, shadowOpacity },	// Quad 1 (top)
			{ qR, qB1, z, 0, 0, 0, 0, 0, shadowOpacity },
			{ qR, qT3, z, 0, 0, 0, 0, 0, 0 },
			{ qL, qT3, z, 0, 0, 0, 0, 0, 0 },
			{ qL, qB3, z, 0, 0, 0, 0, 0, 0 },
			{ qR, qB3, z, 0, 0, 0, 0, 0, 0 },
			{ qR, qT2, z, 0, 0, 0, 0, 0, shadowOpacity },	// Quad 2 (bottom)
			{ qL, qT2, z, 0, 0, 0, 0, 0, shadowOpacity },
		};
		OGL_DrawQuads(shadowQuads, 2, true);
	}
}

static ObjNode* MakePillarboxObject(void)
{
	NewObjectDefinitionType def =
	{
		.genre = CUSTOM_GENRE,
		.flags = STATUS_BIT_OVERLAYPANE | STATUS_BITS_FOR_2D,
		.slot = PILLARBOX_SLOT,
		.scale = 1,
		.projection = kProjectionType2DNDC,
		.drawCall = DrawPillarbox,
	};

	return MakeNewObject(&def);
}

void InitPillarbox(void)
{
	if (gGameView->pillarboxRatio > 0)
	{
		if (gPillarboxMaterial == nil)
		{
			gPillarboxMaterial = MO_GetTextureFromFile(":Images:Pillarbox.jpg", GL_RGB);
		}

		MakePillarboxObject();
	}
	else
	{
		// This fullscreen scene doesn't need a pillarbox.
		// Next time we enter a scene needing a pillarbox, make it fade in.
		gPillarboxBrightness = 0;
	}
}
