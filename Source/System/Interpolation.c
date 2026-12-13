//
// Interpolation.c
//
// Render-only interpolation between race ticks; see interpolation.h.
//
// Interpolated: every ObjNode's BaseTransformMatrix (and the copy its BaseGroup draws
// from), so cars, wheels, drivers, shadows, projectiles, items and skinned characters
// (their skinning follows the blended base transform) move smoothly; and each pane's
// camera. Not interpolated (they draw the latest tick): particles, skid marks, water and
// other UV animation, snow, skeleton joint poses, the cyclorama (it follows the blended
// camera), the infobar and its map, and custom draw functions that read Coord rather
// than BaseTransformMatrix.
//

#include "game.h"
#include "interpolation.h"
#include "ogl_renderer_math.h"
#include "simtick.h"
#include <string.h>

enum
{
	INTERP_PREV_VALID		= 1 << 0,		// PrevTransformMatrix holds the start of the latest tick
	INTERP_SWAPPED			= 1 << 1,		// BaseTransformMatrix is blended; the simulation's is in SimTransformMatrix
	INTERP_SWAPPED_OBJECT	= 1 << 2,		// ...and so is BaseTransformObject->matrix
};

		// Anything that moves farther than this in one tick was placed, not moved (a
		// respawn, a teleport, a camera mode change or rear view) and is drawn where it is
		// now. The fastest things that really move are cars on nitro (about 7,500 units a
		// second) and thrown weapons (about 6,000); this leaves a wide margin above them.

#define	INTERP_SNAP_SPEED		60000.0f						// world units per second
#define	INTERP_SNAP_DISTANCE	(INTERP_SNAP_SPEED / SIM_TICK_HZ)	// per tick

static Boolean				gInterpDrawing = false;
static float				gInterpAlpha = 1.0f;

static Boolean				gPrevCameraValid = false;
static OGLCameraPlacement	gPrevCameraPlacement[MAX_VIEWPORTS];
static OGLCameraPlacement	gSimCameraPlacement[MAX_VIEWPORTS];
static Boolean				gCameraSwapped = false;


/********************* SNAPSHOT *************************/

void InterpolationReset(void)
{
	gPrevCameraValid = false;
}


void InterpolationSnapshotTick(void)
{
	for (ObjNode *node = gFirstNodePtr; node != nil; node = node->NextNode)
	{
		node->PrevTransformMatrix = node->BaseTransformMatrix;
		node->InterpolationFlags = INTERP_PREV_VALID;		// nodes made during this tick stay without: drawn unblended
	}

	if (gGameView)
	{
		memcpy(gPrevCameraPlacement, gGameView->cameraPlacement, sizeof(gPrevCameraPlacement));
		gPrevCameraValid = true;
	}
}


/********************* SWAP IN FOR DRAWING *************************/

static void SwapInMatrix(ObjNode *node, const OGLMatrix4x4 *blended)
{
	MOMatrixObject *mo = node->BaseTransformObject;

	if (!(node->InterpolationFlags & INTERP_SWAPPED))
	{
		node->SimTransformMatrix = node->BaseTransformMatrix;
		node->InterpolationFlags |= INTERP_SWAPPED;
	}

			// Groups draw from their own copy of the matrix. Only replace it if it is that
			// copy; an object that set it to something else keeps drawing that.

	if (mo && memcmp(&mo->matrix, &node->BaseTransformMatrix, sizeof(OGLMatrix4x4)) == 0)
	{
		mo->matrix = *blended;
		node->InterpolationFlags |= INTERP_SWAPPED_OBJECT;
	}

	node->BaseTransformMatrix = *blended;
}


void InterpolationBeginDraw(float alpha)
{
	GAME_ASSERT(!gInterpDrawing);

	if (!(alpha < 1.0f))									// at (or past) the latest tick, or NaN: draw it as is
		return;
	if (alpha < 0.0f)
		alpha = 0.0f;

	gInterpDrawing = true;
	gInterpAlpha = alpha;

			/* OBJECTS */

	for (ObjNode *node = gFirstNodePtr; node != nil; node = node->NextNode)
	{
		if (!(node->InterpolationFlags & INTERP_PREV_VALID)
			|| node->CType == INVALID_NODE_FLAG
			|| node == gCycloramaObj							// DrawTerrain centres it on the (blended) camera
			|| (node->StatusBits & STATUS_BIT_AIMATCAMERA))		// DrawObjects rebuilds it: see InterpolationNodeRebuiltForDraw
		{
			continue;
		}

		if (memcmp(&node->PrevTransformMatrix, &node->BaseTransformMatrix, sizeof(OGLMatrix4x4)) == 0)
			continue;											// didn't move this tick

		OGLMatrix4x4 blended;
		if (OGL_InterpolateTransform(&node->PrevTransformMatrix, &node->BaseTransformMatrix,
									 alpha, INTERP_SNAP_DISTANCE, &blended))
		{
			SwapInMatrix(node, &blended);
		}
	}

			/* CAMERAS */

	if (gPrevCameraValid && gGameView)
	{
		memcpy(gSimCameraPlacement, gGameView->cameraPlacement, sizeof(gSimCameraPlacement));
		gCameraSwapped = true;

		for (int i = 0; i < MAX_VIEWPORTS; i++)
		{
			OGL_InterpolateCameraPlacement(&gPrevCameraPlacement[i], &gSimCameraPlacement[i],
										   alpha, INTERP_SNAP_DISTANCE, &gGameView->cameraPlacement[i]);
		}
	}
}


void InterpolationNodeRebuiltForDraw(ObjNode *theNode)
{
	if (!gInterpDrawing || !(theNode->InterpolationFlags & INTERP_PREV_VALID))
		return;

			// UpdateObjectTransforms just replaced the matrix (and its group's copy): that
			// one is the simulation's now. Its rotation was aimed at this pane's camera;
			// blend only the position.

	theNode->InterpolationFlags &= ~(INTERP_SWAPPED | INTERP_SWAPPED_OBJECT);

	const float *prev = theNode->PrevTransformMatrix.value;
	OGLMatrix4x4 blended = theNode->BaseTransformMatrix;
	float *cur = blended.value;

	float dx = cur[M03] - prev[M03];
	float dy = cur[M13] - prev[M13];
	float dz = cur[M23] - prev[M23];
	float distSq = dx * dx + dy * dy + dz * dz;
	if (!(distSq <= INTERP_SNAP_DISTANCE * INTERP_SNAP_DISTANCE))
		return;

	float back = 1.0f - gInterpAlpha;
	cur[M03] -= dx * back;
	cur[M13] -= dy * back;
	cur[M23] -= dz * back;

	SwapInMatrix(theNode, &blended);
}


/********************* PUT THE SIMULATION'S BACK *************************/

void InterpolationEndDraw(void)
{
	if (!gInterpDrawing)
		return;

	for (ObjNode *node = gFirstNodePtr; node != nil; node = node->NextNode)
	{
		if (!(node->InterpolationFlags & INTERP_SWAPPED))
			continue;

		node->BaseTransformMatrix = node->SimTransformMatrix;
		if ((node->InterpolationFlags & INTERP_SWAPPED_OBJECT) && node->BaseTransformObject)
			node->BaseTransformObject->matrix = node->SimTransformMatrix;
		node->InterpolationFlags &= ~(INTERP_SWAPPED | INTERP_SWAPPED_OBJECT);
	}

	if (gCameraSwapped && gGameView)
		memcpy(gGameView->cameraPlacement, gSimCameraPlacement, sizeof(gSimCameraPlacement));
	gCameraSwapped = false;

	gInterpDrawing = false;
	gInterpAlpha = 1.0f;
}
