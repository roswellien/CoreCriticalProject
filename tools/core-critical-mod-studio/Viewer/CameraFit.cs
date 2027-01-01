using System;
using System.Windows.Media;
using System.Windows.Media.Media3D;

namespace CoreCriticalModStudio.Viewer
{
    public static class CameraFit
    {
        public static bool TryFit(Rect3D bounds, Vector3D forward, Vector3D up, double verticalFovDegrees, double aspect, double nearPlane, double farPlane, out Point3D position, out Vector3D look, out Vector3D cameraUp)
        {
            position = new Point3D();
            look = new Vector3D();
            cameraUp = new Vector3D();

            // Reject empty or invalid inputs
            if (bounds.IsEmpty || (bounds.SizeX == 0 && bounds.SizeY == 0 && bounds.SizeZ == 0) || !double.IsFinite(bounds.SizeX) || !double.IsFinite(bounds.SizeY) || !double.IsFinite(bounds.SizeZ)
                || !double.IsFinite(forward.X) || !double.IsFinite(forward.Y) || !double.IsFinite(forward.Z) || forward.Length == 0
                || !double.IsFinite(up.X) || !double.IsFinite(up.Y) || !double.IsFinite(up.Z) || up.Length == 0
                || !double.IsFinite(verticalFovDegrees) || verticalFovDegrees <= 0 || verticalFovDegrees >= 180
                || !double.IsFinite(aspect) || aspect <= 0
                || !double.IsFinite(nearPlane) || nearPlane <= 0
                || !double.IsFinite(farPlane) || farPlane <= 0 || nearPlane >= farPlane)
            {
                return false;
            }

            forward.Normalize();
            up.Normalize();
            Vector3D right = Vector3D.CrossProduct(forward, up);
            if (right.Length < 0.0001)
            {
                return false;
            }
            right.Normalize();
            cameraUp = Vector3D.CrossProduct(right, forward);

            Point3D center = new(bounds.X + bounds.SizeX / 2, bounds.Y + bounds.SizeY / 2, bounds.Z + bounds.SizeZ / 2);
            double minDistance = 0;
            double maxDistance = farPlane;

            double ty = Math.Tan(verticalFovDegrees * Math.PI / 360);
            double tx = ty * aspect;

            for (int i = 0; i < 2; i++)
            {
                for (int j = 0; j < 2; j++)
                {
                    for (int k = 0; k < 2; k++)
                    {
                        Vector3D p = new Vector3D((i == 0 ? -1 : 1) * bounds.SizeX / 2, (j == 0 ? -1 : 1) * bounds.SizeY / 2, (k == 0 ? -1 : 1) * bounds.SizeZ / 2);
                        double d = Vector3D.DotProduct(p, forward);
                        double x = Math.Abs(Vector3D.DotProduct(p, right));
                        double y = Math.Abs(Vector3D.DotProduct(p, cameraUp));
                        minDistance = Math.Max(minDistance, Math.Max(nearPlane * 1.001, 1.08 * Math.Max(x / tx, y / ty)) - d);
                        maxDistance = Math.Min(maxDistance, farPlane * 0.999 - d);
                    }
                }
            }

            if (!double.IsFinite(minDistance) || minDistance <= 0 || minDistance > maxDistance)
            {
                return false;
            }

            position = center - forward * minDistance;
            look = center - position;

            if (!double.IsFinite(look.X) || !double.IsFinite(look.Y) || !double.IsFinite(look.Z) || look.Length == 0)
            {
                return false;
            }

            return true;
        }
    }
}
