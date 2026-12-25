<?php

declare(strict_types=1);

namespace Pam\Desktop;

use Pam\Desktop\Plugin\MovedToPlugin;

/*
 * Deprecated since 1.46.0: ImageTextLayerStyle is a mobile capability that PAM Desktop does not
 * provide. The name stays an alias of \Pam\Desktop\MediaEditor\ImageTextLayerStyle for a package
 * that defines that class; without one, using it throws a PluginException.
 */
MovedToPlugin::alias('Pam\\Desktop\\ImageTextLayerStyle', 'Pam\\Desktop\\MediaEditor\\ImageTextLayerStyle');
