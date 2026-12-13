/*
 * tb-gyro.c - TB710FU (SM8650) gyroscope D-Bus bridge
 *
 * The IMU (Bosch BMI3x0) is owned by the DSP (Qualcomm Sensor Core); the AP
 * cannot access it directly. This daemon opens the SSC "gyro" data type via
 * libssc and publishes the angular velocity on the system bus.
 *
 * Bus name:   org.tb710fu.Gyroscope
 * Object:     /org/tb710fu/Gyroscope
 * Interface:  org.tb710fu.Gyroscope
 *
 * On-demand: D-Bus activation starts this daemon on first method/property
 * access. It exits after 15 s idle unless a client called Subscribe()
 * (long-lived signal subscribers must do this; Unsubscribe() or disconnect
 * releases the hold).
 *
 * Units: libssc/proto calls the values "velocity in m/s", but for a gyroscope
 * they are angular velocity; values are in rad/s (DSP convention). Values are
 * sensor-native unless the mount matrix is applied (default: same rotation as
 * the accelerometer udev rule on this device).
 *
 * Build on device:
 *   gcc -O2 -Wall -Wextra -o tb-gyro tb-gyro.c \
 *       $(pkg-config --cflags --libs libssc gio-2.0) -lm
 */

#define _GNU_SOURCE
#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <libssc.h>
#include <math.h>
#include <signal.h>
#include <string.h>

#define BUS_NAME    "org.tb710fu.Gyroscope"
#define OBJECT_PATH "/org/tb710fu/Gyroscope"
#define IFACE_NAME  "org.tb710fu.Gyroscope"
#define IDLE_SECONDS 15

/* Same rotation as ACCEL_MOUNT_MATRIX in 81-tb-accel-mount-matrix.rules.
 * Override with TB_GYRO_MOUNT_MATRIX="0,1,0;-1,0,0;0,0,1", or set to
 * "identity" to publish raw sensor axes. */
#define DEFAULT_MOUNT_MATRIX "0,1,0;-1,0,0;0,0,1"

static const gchar introspection_xml[] =
    "<node>"
    "  <interface name='org.tb710fu.Gyroscope'>"
    "    <method name='GetAngularVelocity'>"
    "      <arg type='d' name='x' direction='out'/>"
    "      <arg type='d' name='y' direction='out'/>"
    "      <arg type='d' name='z' direction='out'/>"
    "      <arg type='t' name='timestamp_us' direction='out'/>"
    "    </method>"
    "    <method name='GetInfo'>"
    "      <arg type='s' name='vendor' direction='out'/>"
    "      <arg type='s' name='name' direction='out'/>"
    "      <arg type='s' name='mount_matrix' direction='out'/>"
    "      <arg type='d' name='sample_rate' direction='out'/>"
    "    </method>"
    "    <method name='Subscribe'/>"
    "    <method name='Unsubscribe'/>"
    "    <signal name='Measurement'>"
    "      <arg type='d' name='x'/>"
    "      <arg type='d' name='y'/>"
    "      <arg type='d' name='z'/>"
    "      <arg type='t' name='timestamp_us'/>"
    "    </signal>"
    "    <property name='X' type='d' access='read'/>"
    "    <property name='Y' type='d' access='read'/>"
    "    <property name='Z' type='d' access='read'/>"
    "    <property name='TimestampUS' type='t' access='read'/>"
    "    <property name='Sequence' type='t' access='read'/>"
    "    <property name='Available' type='b' access='read'/>"
    "    <property name='SampleRate' type='d' access='read'/>"
    "    <property name='MountMatrix' type='s' access='read'/>"
    "    <property name='Vendor' type='s' access='read'/>"
    "    <property name='Name' type='s' access='read'/>"
    "  </interface>"
    "</node>";

typedef struct {
    GMainLoop *loop;
    GDBusConnection *connection;
    SSCSensorGyroscope *gyro;
    guint owner_id;
    guint registration_id;
    guint retry_source;
    guint idle_source;
    GHashTable *subscribers;  /* sender unique name -> GDBus watch id */

    gdouble x;
    gdouble y;
    gdouble z;
    gint64 timestamp_us;
    guint64 sequence;
    gboolean available;

    gdouble mount[3][3];
    gchar *mount_text;
    gchar *vendor;
    gchar *name;

    gint64 last_sample_us;
    gint64 rate_window_start;
    gint64 last_prop_emit;
    gdouble rate_accum;
    guint rate_count;
    gdouble sample_rate;
} GyroService;

static GDBusNodeInfo *introspection_data = NULL;

static void start_gyro (GyroService *self);

/* ------------------------------------------------------------------ utils */

static gboolean
parse_mount_matrix (const gchar *text, gdouble out[3][3])
{
    g_auto(GStrv) rows = NULL;
    gint i;
    gdouble sum = 0.0;

    if (!text)
        return FALSE;

    rows = g_strsplit (text, ";", 3);
    for (i = 0; i < 3; i++) {
        g_auto(GStrv) cols = NULL;
        gint j;

        if (!rows[i])
            return FALSE;
        cols = g_strsplit (rows[i], ",", 3);
        if (g_strv_length (cols) != 3)
            return FALSE;
        for (j = 0; j < 3; j++) {
            gchar *end = NULL;
            gdouble v = g_ascii_strtod (cols[j], &end);
            if (end == cols[j] || (end && *end != '\0'))
                return FALSE;
            out[i][j] = v;
            sum += fabs (v);
        }
    }
    return sum > 0.0;
}

static void
emit_properties (GyroService *self, gboolean force)
{
    gint64 now = g_get_monotonic_time ();
    GVariantBuilder builder;
    GError *error = NULL;

    /* Throttle properties to ~10 Hz; the Measurement signal carries every
     * sample for consumers that need full rate. */
    if (!force && now - self->last_prop_emit < 100000)
        return;
    self->last_prop_emit = now;

    if (!self->connection)
        return;

    g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));
    g_variant_builder_add (&builder, "{sv}", "X", g_variant_new_double (self->x));
    g_variant_builder_add (&builder, "{sv}", "Y", g_variant_new_double (self->y));
    g_variant_builder_add (&builder, "{sv}", "Z", g_variant_new_double (self->z));
    g_variant_builder_add (&builder, "{sv}", "TimestampUS",
                           g_variant_new_uint64 ((guint64) self->timestamp_us));
    g_variant_builder_add (&builder, "{sv}", "Sequence",
                           g_variant_new_uint64 (self->sequence));
    g_variant_builder_add (&builder, "{sv}", "Available",
                           g_variant_new_boolean (self->available));
    g_variant_builder_add (&builder, "{sv}", "SampleRate",
                           g_variant_new_double (self->sample_rate));

    /* GLib 2.90 has no g_dbus_connection_emit_properties_changed(); emit the
     * standard org.freedesktop.DBus.Properties.PropertiesChanged signal. */
    if (!g_dbus_connection_emit_signal (
            self->connection, NULL, OBJECT_PATH,
            "org.freedesktop.DBus.Properties", "PropertiesChanged",
            g_variant_new ("(sa{sv}as)", IFACE_NAME, &builder, NULL), &error)) {
        g_warning ("Failed to emit properties: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
    }
    g_variant_builder_clear (&builder);
}

/* -------------------------------------------------------------- sensor cb */

static void
on_measurement (SSCSensorGyroscope *sensor,
                gfloat vx, gfloat vy, gfloat vz,
                gpointer user_data)
{
    GyroService *self = user_data;
    gdouble x, y, z;
    gint64 now;
    GError *error = NULL;

    (void) sensor;

    x = self->mount[0][0] * vx + self->mount[0][1] * vy + self->mount[0][2] * vz;
    y = self->mount[1][0] * vx + self->mount[1][1] * vy + self->mount[1][2] * vz;
    z = self->mount[2][0] * vx + self->mount[2][1] * vy + self->mount[2][2] * vz;

    now = g_get_monotonic_time ();
    self->x = x;
    self->y = y;
    self->z = z;
    self->timestamp_us = now;
    self->sequence++;

    if (self->last_sample_us > 0 && now > self->last_sample_us) {
        gdouble dt = (gdouble) (now - self->last_sample_us) / 1000000.0;
        if (dt > 0.0 && dt < 1.0) {
            self->rate_accum += 1.0 / dt;
            self->rate_count++;
        }
    }
    self->last_sample_us = now;

    if (self->rate_window_start == 0)
        self->rate_window_start = now;
    else if (now - self->rate_window_start > 2000000 && self->rate_count > 0) {
        self->sample_rate = self->rate_accum / self->rate_count;
        self->rate_accum = 0.0;
        self->rate_count = 0;
        self->rate_window_start = now;
        emit_properties (self, TRUE);
    }

    if (self->connection) {
        if (!g_dbus_connection_emit_signal (self->connection, NULL, OBJECT_PATH,
                                            IFACE_NAME, "Measurement",
                                            g_variant_new ("(dddt)", x, y, z,
                                                           (guint64) now),
                                            &error)) {
            g_warning ("Failed to emit Measurement: %s",
                       error ? error->message : "unknown");
            g_clear_error (&error);
        }
    }
    emit_properties (self, FALSE);
}

static gboolean
retry_cb (gpointer user_data)
{
    GyroService *self = user_data;
    self->retry_source = 0;
    start_gyro (self);
    return G_SOURCE_REMOVE;
}

static void
stop_gyro (GyroService *self)
{
    GError *error = NULL;

    if (!self->gyro)
        return;

    self->available = FALSE;
    g_signal_handlers_disconnect_by_func (self->gyro,
                                          G_CALLBACK (on_measurement), self);
    if (!ssc_sensor_gyroscope_close_sync (self->gyro, NULL, &error)) {
        g_warning ("Failed to close gyroscope: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
    }
    g_clear_object (&self->gyro);
    emit_properties (self, TRUE);
}

static void
start_gyro (GyroService *self)
{
    GError *error = NULL;
    SSCSensorGyroscope *gyro = NULL;
    gchar *vendor = NULL;
    gchar *name = NULL;

    gyro = ssc_sensor_gyroscope_new_sync (NULL, &error);
    if (!gyro) {
        g_warning ("Cannot find SSC gyro sensor: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
        goto fail;
    }

    g_object_get (gyro,
                  SSC_SENSOR_VENDOR, &vendor,
                  SSC_SENSOR_NAME, &name,
                  NULL);
    g_free (self->vendor);
    g_free (self->name);
    self->vendor = vendor ? g_steal_pointer (&vendor) : g_strdup ("unknown");
    self->name = name ? g_steal_pointer (&name) : g_strdup ("unknown");

    g_signal_connect (gyro, "measurement", G_CALLBACK (on_measurement), self);

    if (!ssc_sensor_gyroscope_open_sync (gyro, NULL, &error)) {
        g_warning ("Cannot open SSC gyro sensor: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
        g_object_unref (gyro);
        goto fail;
    }

    self->gyro = gyro;
    self->available = TRUE;
    self->last_sample_us = 0;
    self->rate_window_start = 0;
    g_message ("Gyroscope ready: vendor=%s name=%s mount=%s",
               self->vendor, self->name, self->mount_text);
    emit_properties (self, TRUE);
    return;

fail:
    self->available = FALSE;
    emit_properties (self, TRUE);
    if (self->retry_source == 0)
        self->retry_source = g_timeout_add_seconds (5, retry_cb, self);
}

/* --------------------------------------------------- on-demand / idle exit */

static gboolean idle_cb (gpointer user_data);

static void
check_idle (GyroService *self)
{
    if (g_hash_table_size (self->subscribers) > 0) {
        if (self->idle_source) {
            g_source_remove (self->idle_source);
            self->idle_source = 0;
        }
    } else if (self->idle_source == 0 && self->connection) {
        self->idle_source = g_timeout_add_seconds (IDLE_SECONDS, idle_cb, self);
    }
}

static void
reset_idle (GyroService *self)
{
    if (self->idle_source)
        g_source_remove (self->idle_source);
    self->idle_source = g_timeout_add_seconds (IDLE_SECONDS, idle_cb, self);
}

static gboolean
idle_cb (gpointer user_data)
{
    GyroService *self = user_data;
    self->idle_source = 0;

    if (g_hash_table_size (self->subscribers) == 0) {
        g_message ("No subscribers for %d seconds, exiting", IDLE_SECONDS);
        g_main_loop_quit (self->loop);
    }
    return G_SOURCE_REMOVE;
}

static void
on_sender_vanished (GDBusConnection *connection,
                    const gchar *name,
                    gpointer user_data)
{
    GyroService *self = user_data;
    gpointer watch_id = g_hash_table_lookup (self->subscribers, name);

    (void) connection;
    if (!watch_id)
        return;

    g_bus_unwatch_name (GPOINTER_TO_UINT (watch_id));
    g_hash_table_remove (self->subscribers, name);
    g_message ("Subscriber %s gone (%u left)", name,
               g_hash_table_size (self->subscribers));
    check_idle (self);
}

static void
add_subscriber (GyroService *self, const gchar *sender)
{
    guint watch_id;

    if (!sender || g_hash_table_contains (self->subscribers, sender))
        return;

    watch_id = g_bus_watch_name_on_connection (
        self->connection, sender, G_BUS_NAME_WATCHER_FLAGS_NONE,
        NULL, on_sender_vanished, self, NULL);
    g_hash_table_insert (self->subscribers, g_strdup (sender),
                         GUINT_TO_POINTER (watch_id));
    g_message ("Subscriber %s added (%u total)", sender,
               g_hash_table_size (self->subscribers));
    check_idle (self);
}

static void
remove_subscriber (GyroService *self, const gchar *sender)
{
    gpointer watch_id = g_hash_table_lookup (self->subscribers, sender);

    if (!watch_id)
        return;

    g_bus_unwatch_name (GPOINTER_TO_UINT (watch_id));
    g_hash_table_remove (self->subscribers, sender);
    g_message ("Subscriber %s unsubscribed (%u left)", sender,
               g_hash_table_size (self->subscribers));
    check_idle (self);
}

/* ----------------------------------------------------------- D-Bus callbacks */

static void
on_method_call (GDBusConnection *connection,
                const gchar *sender,
                const gchar *object_path,
                const gchar *interface_name,
                const gchar *method_name,
                GVariant *parameters,
                GDBusMethodInvocation *invocation,
                gpointer user_data)
{
    GyroService *self = user_data;

    (void) connection;
    (void) object_path;
    (void) interface_name;
    (void) parameters;

    reset_idle (self);

    if (g_strcmp0 (method_name, "Subscribe") == 0) {
        add_subscriber (self, sender);
        g_dbus_method_invocation_return_value (invocation, NULL);
    } else if (g_strcmp0 (method_name, "Unsubscribe") == 0) {
        remove_subscriber (self, sender);
        g_dbus_method_invocation_return_value (invocation, NULL);
    } else if (g_strcmp0 (method_name, "GetAngularVelocity") == 0) {
        g_dbus_method_invocation_return_value (
            invocation,
            g_variant_new ("(dddt)", self->x, self->y, self->z,
                           (guint64) self->timestamp_us));
    } else if (g_strcmp0 (method_name, "GetInfo") == 0) {
        g_dbus_method_invocation_return_value (
            invocation,
            g_variant_new ("(sssd)", self->vendor ? self->vendor : "unknown",
                           self->name ? self->name : "unknown",
                           self->mount_text, self->sample_rate));
    } else {
        g_dbus_method_invocation_return_error (
            invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
            "Unknown method: %s", method_name);
    }
}

static GVariant *
on_get_property (GDBusConnection *connection,
                 const gchar *sender,
                 const gchar *object_path,
                 const gchar *interface_name,
                 const gchar *property_name,
                 GError **error,
                 gpointer user_data)
{
    GyroService *self = user_data;

    (void) connection;
    (void) sender;
    (void) object_path;
    (void) interface_name;

    reset_idle (self);

    if (g_strcmp0 (property_name, "X") == 0)
        return g_variant_new_double (self->x);
    if (g_strcmp0 (property_name, "Y") == 0)
        return g_variant_new_double (self->y);
    if (g_strcmp0 (property_name, "Z") == 0)
        return g_variant_new_double (self->z);
    if (g_strcmp0 (property_name, "TimestampUS") == 0)
        return g_variant_new_uint64 ((guint64) self->timestamp_us);
    if (g_strcmp0 (property_name, "Sequence") == 0)
        return g_variant_new_uint64 (self->sequence);
    if (g_strcmp0 (property_name, "Available") == 0)
        return g_variant_new_boolean (self->available);
    if (g_strcmp0 (property_name, "SampleRate") == 0)
        return g_variant_new_double (self->sample_rate);
    if (g_strcmp0 (property_name, "MountMatrix") == 0)
        return g_variant_new_string (self->mount_text);
    if (g_strcmp0 (property_name, "Vendor") == 0)
        return g_variant_new_string (self->vendor ? self->vendor : "unknown");
    if (g_strcmp0 (property_name, "Name") == 0)
        return g_variant_new_string (self->name ? self->name : "unknown");

    g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                 "Unknown property: %s", property_name);
    return NULL;
}

static const GDBusInterfaceVTable interface_vtable = {
    .method_call = on_method_call,
    .get_property = on_get_property
    /* read-only: no set_property */
};

static void
on_bus_acquired (GDBusConnection *connection,
                 const gchar *name,
                 gpointer user_data)
{
    GyroService *self = user_data;
    GError *error = NULL;

    (void) name;
    self->connection = connection;

    self->registration_id = g_dbus_connection_register_object (
        connection, OBJECT_PATH, introspection_data->interfaces[0],
        &interface_vtable, self, NULL, &error);
    if (self->registration_id == 0) {
        g_warning ("Cannot register D-Bus object: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
        g_main_loop_quit (self->loop);
        return;
    }

    g_message ("Registered %s on system bus", BUS_NAME);
    start_gyro (self);
    check_idle (self);
}

static void
on_name_acquired (GDBusConnection *connection, const gchar *name, gpointer user_data)
{
    (void) connection;
    (void) user_data;
    g_message ("Acquired D-Bus name %s", name);
}

static void
on_name_lost (GDBusConnection *connection, const gchar *name, gpointer user_data)
{
    GyroService *self = user_data;
    (void) connection;
    g_warning ("Lost D-Bus name %s, exiting", name);
    g_main_loop_quit (self->loop);
}

static gboolean
on_shutdown_signal (gpointer user_data)
{
    GyroService *self = user_data;
    g_message ("Received termination signal, shutting down");
    g_main_loop_quit (self->loop);
    return G_SOURCE_REMOVE;
}

int
main (int argc, char **argv)
{
    GyroService self = { 0 };
    GError *error = NULL;
    const gchar *matrix_text;
    gint exit_code = 1;

    (void) argc;
    (void) argv;

    matrix_text = g_getenv ("TB_GYRO_MOUNT_MATRIX");
    if (!matrix_text || g_strcmp0 (matrix_text, "identity") == 0) {
        if (matrix_text && g_strcmp0 (matrix_text, "identity") == 0) {
            gdouble identity[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            memcpy (self.mount, identity, sizeof (identity));
            self.mount_text = g_strdup ("identity");
        } else {
            if (!parse_mount_matrix (DEFAULT_MOUNT_MATRIX, self.mount)) {
                g_printerr ("Invalid built-in mount matrix\n");
                return 1;
            }
            self.mount_text = g_strdup (DEFAULT_MOUNT_MATRIX);
        }
    } else {
        if (!parse_mount_matrix (matrix_text, self.mount)) {
            g_printerr ("Invalid TB_GYRO_MOUNT_MATRIX: %s\n", matrix_text);
            return 1;
        }
        self.mount_text = g_strdup (matrix_text);
    }

    self.vendor = g_strdup ("unknown");
    self.name = g_strdup ("unknown");
    self.subscribers = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    self.loop = g_main_loop_new (NULL, FALSE);

    introspection_data = g_dbus_node_info_new_for_xml (introspection_xml, &error);
    if (!introspection_data) {
        g_printerr ("Invalid introspection XML: %s\n",
                    error ? error->message : "unknown");
        g_clear_error (&error);
        goto cleanup;
    }

    self.owner_id = g_bus_own_name (G_BUS_TYPE_SYSTEM, BUS_NAME,
                                    G_BUS_NAME_OWNER_FLAGS_NONE,
                                    on_bus_acquired, on_name_acquired,
                                    on_name_lost, &self, NULL);
    g_unix_signal_add (SIGTERM, on_shutdown_signal, &self);
    g_unix_signal_add (SIGINT, on_shutdown_signal, &self);

    g_main_loop_run (self.loop);
    exit_code = 0;

cleanup:
    stop_gyro (&self);
    if (self.retry_source)
        g_source_remove (self.retry_source);
    if (self.idle_source)
        g_source_remove (self.idle_source);
    if (self.subscribers) {
        GHashTableIter iter;
        gpointer key, value;
        g_hash_table_iter_init (&iter, self.subscribers);
        while (g_hash_table_iter_next (&iter, &key, &value))
            g_bus_unwatch_name (GPOINTER_TO_UINT (value));
        g_hash_table_destroy (self.subscribers);
    }
    if (self.registration_id && self.connection)
        g_dbus_connection_unregister_object (self.connection,
                                             self.registration_id);
    if (self.owner_id)
        g_bus_unown_name (self.owner_id);
    if (introspection_data)
        g_dbus_node_info_unref (introspection_data);
    if (self.loop)
        g_main_loop_unref (self.loop);
    g_free (self.mount_text);
    g_free (self.vendor);
    g_free (self.name);
    return exit_code;
}
