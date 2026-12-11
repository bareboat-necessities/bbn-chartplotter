import java.awt.image.BufferedImage;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import javax.imageio.ImageIO;
import org.openstreetmap.josm.data.Bounds;
import org.openstreetmap.josm.data.ProjectionBounds;
import org.openstreetmap.josm.data.Version;
import org.openstreetmap.josm.data.coor.EastNorth;
import org.openstreetmap.josm.data.osm.DataSet;
import org.openstreetmap.josm.data.preferences.JosmBaseDirectories;
import org.openstreetmap.josm.data.preferences.JosmUrls;
import org.openstreetmap.josm.data.projection.Projection;
import org.openstreetmap.josm.data.projection.ProjectionRegistry;
import org.openstreetmap.josm.data.projection.Projections;
import org.openstreetmap.josm.gui.mappaint.RenderingHelper;
import org.openstreetmap.josm.gui.mappaint.RenderingHelper.StyleData;
import org.openstreetmap.josm.io.OsmReader;
import org.openstreetmap.josm.spi.preferences.Config;
import org.openstreetmap.josm.spi.preferences.MemoryPreferences;
import org.openstreetmap.josm.tools.Territories;

/** Runs JOSM's headless map painter and reports the effective projected camera. */
class RenderOsmReference {
    public static void main(String[] args) throws Exception {
        Config.setBaseDirectoriesProvider(JosmBaseDirectories.getInstance());
        Config.setPreferencesInstance(new MemoryPreferences());
        Config.setUrlsProvider(JosmUrls.getInstance());
        Config.getPref().putBoolean("mappaint.auto_reload_local_styles", false);
        Projection projection = Projections.getProjectionByCode("EPSG:3857");
        ProjectionRegistry.setProjection(projection);
        Territories.initializeInternalData();

        var camera = args[3].split(",");
        if (camera.length != 4) {
            throw new IllegalArgumentException("Expected four EPSG:3857 bounds");
        }
        var southwest = new EastNorth(Double.parseDouble(camera[0]), Double.parseDouble(camera[1]));
        var northeast = new EastNorth(Double.parseDouble(camera[2]), Double.parseDouble(camera[3]));
        Bounds bounds = new Bounds(projection.eastNorth2latlon(southwest),
                projection.eastNorth2latlon(northeast), false);
        var projected = new ProjectionBounds();
        projected.extend(projection.latlon2eastNorth(bounds.getMin()));
        projected.extend(projection.latlon2eastNorth(bounds.getMax()));
        int width = Integer.parseInt(args[4]);
        int height = Integer.parseInt(args[5]);
        double scale = (projected.maxEast - projected.minEast) / width;
        if (Math.abs((projected.maxNorth - projected.minNorth) - height * scale) > 1e-4) {
            throw new IllegalArgumentException("Reference camera does not match the image aspect ratio");
        }

        var standard = new StyleData();
        standard.styleUrl = args[6];
        standard.settings.put("highway_labels", "true");
        var seamarks = new StyleData();
        seamarks.styleUrl = args[2];
        DataSet data;
        try (InputStream source = Files.newInputStream(Path.of(args[0]))) {
            data = OsmReader.parseDataSet(source, null);
        }
        if (data.allPrimitives().isEmpty()) {
            throw new IllegalStateException("JOSM loaded an empty source dataset");
        }
        var renderer = new RenderingHelper(data, bounds, scale, List.of(standard, seamarks));
        renderer.setFillBackground(false);
        BufferedImage image = renderer.render();
        if (image.getWidth() != width || image.getHeight() != height) {
            throw new IllegalStateException("JOSM adjusted the reference dimensions");
        }
        if (!ImageIO.write(image, "png", Path.of(args[1]).toFile())) {
            throw new IllegalStateException("JOSM failed to encode the reference PNG");
        }
        System.out.println(Version.getInstance().getAgentString());
        System.out.printf(Locale.ROOT, "Read %d original OSM primitives%n", data.allPrimitives().size());
        System.out.printf(Locale.ROOT, "Reference EPSG:3857 extent %.15g,%.15g,%.15g,%.15g%n",
                projected.minEast, projected.minNorth, projected.maxEast, projected.maxNorth);
        System.exit(0);
    }
}
