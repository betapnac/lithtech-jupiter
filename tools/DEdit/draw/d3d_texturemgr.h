//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//

// Defines the texture management routines for the Direct3D 9 renderer.

#ifndef __D3D_TEXTUREMGR_H__
#define __D3D_TEXTUREMGR_H__

	class  D3DRender;
	class  CEditPoly;
	class  CPrePoly;
	struct IDirect3DTexture9;

	BOOL d3d_InitTextureStuff(D3DRender *pRender);
	void d3d_TermTextureStuff(D3DRender *pRender);
	void d3d_UnloadAllSharedTextures(DLink *pTexturesList);

	BOOL d3d_SetupPolyTexture(D3DRender *pRender, DFileIdent_t *pTextureFile, DFileIdent_t *pDetailFile);
	void d3d_UnsetDetailTexture(D3DRender* pRender);

	void d3d_ApplyTextureTransforms(D3DRender *pRender, BOOL bHasDetail);
	void d3d_ResetTextureTransforms(D3DRender *pRender);

#endif  // __D3D_TEXTUREMGR_H__
