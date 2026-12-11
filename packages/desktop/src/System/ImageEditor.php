<?php

declare(strict_types=1);

namespace Pam\Desktop\System;

use Pam\Desktop\Plugin\MovedToPlugin;

/*
 * Deprecated since 1.46.0: ImageEditor is a mobile capability that PAM Desktop does not provide.
 * The name stays an alias of \Pam\Desktop\MediaEditor\ImageEditor for a package that defines that
 * class; without one, using it throws a PluginException.
 */
MovedToPlugin::alias('Pam\\Desktop\\System\\ImageEditor', 'Pam\\Desktop\\MediaEditor\\ImageEditor');
