/* Procman
 * Copyright (C) 2001 Kevin Vandersloot
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <config.h>

#include <adwaita.h>
#include <epoxy/gl.h>
#include <locale.h>
#include <string.h>
#include <glib/gi18n.h>

#include "application.h"

/* Whether OpenGL on @display is rendered on the CPU (llvmpipe and friends:
 * remote and headless sessions, VMs without a virtual GPU). */
static bool
gl_is_software (GdkDisplay *display)
{
  GdkGLContext *context = gdk_display_create_gl_context (display, NULL);

  if (context == NULL)
    return true;

  bool software = true;
  if (gdk_gl_context_realize (context, NULL))
    {
      gdk_gl_context_make_current (context);
      const char *renderer = (const char *) glGetString (GL_RENDERER);
      software = renderer == NULL
                 || strstr (renderer, "llvmpipe") != NULL
                 || strstr (renderer, "softpipe") != NULL
                 || strstr (renderer, "swrast") != NULL;
      gdk_gl_context_clear_current ();
    }
  g_object_unref (context);

  return software;
}


int
main (int   argc,
      char *argv[])
{
  bindtextdomain (GETTEXT_PACKAGE, GNOMELOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);
  setlocale (LC_ALL, "");

  adw_init ();

  /* The graphs scroll cached textures, which the GL/Vulkan renderers only
   * composite: far cheaper than the cairo renderer, which redraws every
   * damaged pixel on the CPU. Where OpenGL is software rendered (remote and
   * headless sessions, VMs) the cairo renderer is several times cheaper than
   * the GPU renderers on top of a software rasterizer. An explicit
   * GSK_RENDERER takes precedence. */
  GdkDisplay *display = gdk_display_get_default ();
  if (display && g_getenv ("GSK_RENDERER") == NULL && gl_is_software (display))
    g_setenv ("GSK_RENDERER", "cairo", TRUE);

  Glib::RefPtr<GsmApplication> application = GsmApplication::get ();

  return application->run (argc, argv);
}
